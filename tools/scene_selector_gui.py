#!/usr/bin/env python3
r"""
OStimGTA Scene Selector & Montage Studio (Local Web GUI)
- Browse, play, select/reject extracted 16:9 scene clips (synced with SELECTED\ folder)
- Non-destructive per-clip In/Out sub-trimming with keyboard shortcuts
- Interactive visual Re-Crop editor on the original OBS recording (re-renders via NVENC)
- One-click Export of Selected clips to MP4 (1080p60 / <25MB Discord), GIF (palettegen), or WebM

Usage:
    python scene_selector_gui.py [--dir "C:\\Users\\imperator\\Videos\\OStimGTA_Scenes"] [--port 8765]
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
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEFAULT_SCENES_DIR = r"C:\Users\imperator\Videos\OStimGTA_Scenes"
DEFAULT_SOURCE_VID = r"C:\Users\imperator\Videos\2026-12-18 23-37-45.mp4"
SRC_W, SRC_H = 2560, 1440


class AppState:
    def __init__(self, scenes_dir: str, source_vid: str):
        self.scenes_dir = os.path.abspath(scenes_dir)
        self.selected_dir = os.path.join(self.scenes_dir, "SELECTED")
        self.exports_dir = os.path.join(self.scenes_dir, "EXPORTS")
        self.source_vid = source_vid
        self.index_path = os.path.join(self.scenes_dir, "_scenes_index.json")
        self.ui_state_path = os.path.join(self.scenes_dir, "_selector_state.json")
        os.makedirs(self.selected_dir, exist_ok=True)
        os.makedirs(self.exports_dir, exist_ok=True)

        self.lock = threading.Lock()
        self.scenes = []
        self.selected_order = []       # list of filenames (all good clips in SELECTED\)
        self.excluded_from_final = set()  # good selected clips kept in reserve (excluded from final export)
        self.rejected = set()          # set of filenames
        self.trims = {}                # filename -> {"in": float, "out": float}
        self.versions = {}        # filename -> int cache-buster after recrop
        self.export_job = {
            "running": False,
            "progress": 0,
            "status": "idle",
            "output_file": None,
            "output_size_mb": 0.0,
            "error": None,
        }
        self.load()

    def load(self):
        with self.lock:
            if os.path.exists(self.index_path):
                with open(self.index_path, "r", encoding="utf-8") as f:
                    self.scenes = json.load(f)
            else:
                # Fallback: scan mp4 files directly
                self.scenes = []
                for i, fn in enumerate(sorted(os.listdir(self.scenes_dir)), 1):
                    if fn.lower().endswith(".mp4"):
                        self.scenes.append({
                            "idx": i, "name": os.path.splitext(fn)[0], "pack": "",
                            "actors": 2, "t_start": 0.0, "t_end": 10.0, "dur": 10.0,
                            "crop": [0, 0, SRC_W, SRC_H], "filename": fn,
                        })

            if os.path.exists(self.ui_state_path):
                try:
                    with open(self.ui_state_path, "r", encoding="utf-8") as f:
                        st = json.load(f)
                    self.selected_order = list(st.get("selected_order", []))
                    self.excluded_from_final = set(st.get("excluded_from_final", []))
                    self.rejected = set(st.get("rejected", []))
                    self.trims = dict(st.get("trims", {}))
                except Exception:
                    pass

            # Sync with actual SELECTED\ folder on disk (in case user dragged files in Explorer)
            valid_fns = {s["filename"] for s in self.scenes}
            disk_sel = {
                fn for fn in os.listdir(self.selected_dir)
                if fn.lower().endswith(".mp4") and fn in valid_fns
            }
            # Keep existing order for files still on disk, append any newly dropped files
            self.selected_order = [fn for fn in self.selected_order if fn in disk_sel]
            for fn in sorted(disk_sel):
                if fn not in self.selected_order:
                    self.selected_order.append(fn)
            self._save_ui_state_locked()

    def _save_ui_state_locked(self):
        data = {
            "selected_order": self.selected_order,
            "excluded_from_final": sorted(self.excluded_from_final),
            "rejected": sorted(self.rejected),
            "trims": self.trims,
        }
        with open(self.ui_state_path, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2, ensure_ascii=False)

    def _save_index_locked(self):
        with open(self.index_path, "w", encoding="utf-8") as f:
            json.dump(self.scenes, f, indent=2, ensure_ascii=False)

    def get_snapshot(self):
        with self.lock:
            # Quick re-sync with disk SELECTED\
            valid_fns = {s["filename"] for s in self.scenes}
            disk_sel = {
                fn for fn in os.listdir(self.selected_dir)
                if fn.lower().endswith(".mp4") and fn in valid_fns
            }
            changed = False
            new_order = [fn for fn in self.selected_order if fn in disk_sel]
            for fn in sorted(disk_sel):
                if fn not in new_order:
                    new_order.append(fn)
            if new_order != self.selected_order:
                self.selected_order = new_order
                changed = True
            if changed:
                self._save_ui_state_locked()

            return {
                "scenes_dir": self.scenes_dir,
                "selected_dir": self.selected_dir,
                "exports_dir": self.exports_dir,
                "has_source_vid": os.path.exists(self.source_vid),
                "src_w": SRC_W,
                "src_h": SRC_H,
                "scenes": self.scenes,
                "selected_order": self.selected_order,
                "excluded_from_final": sorted(self.excluded_from_final),
                "rejected": sorted(self.rejected),
                "trims": self.trims,
                "versions": self.versions,
                "export_job": dict(self.export_job),
            }

    def toggle_select(self, filename: str, force_state=None):
        with self.lock:
            src = os.path.join(self.scenes_dir, filename)
            dst = os.path.join(self.selected_dir, filename)
            if not os.path.exists(src):
                return False, "File not found"
            currently_selected = filename in self.selected_order
            want = (not currently_selected) if force_state is None else bool(force_state)
            if want:
                if not os.path.exists(dst):
                    shutil.copy2(src, dst)
                if filename not in self.selected_order:
                    self.selected_order.append(filename)
                self.rejected.discard(filename)
            else:
                if os.path.exists(dst):
                    os.remove(dst)
                self.selected_order = [f for f in self.selected_order if f != filename]
                self.excluded_from_final.discard(filename)
            self._save_ui_state_locked()
            return True, "ok"

    def toggle_final(self, filename: str, force_include=None):
        """Toggle whether a good/selected clip is included in final export or parked in reserve."""
        with self.lock:
            src = os.path.join(self.scenes_dir, filename)
            dst = os.path.join(self.selected_dir, filename)
            if not os.path.exists(src):
                return False, "File not found"
            # Ensure clip is in SELECTED\ (marked good)
            if filename not in self.selected_order:
                if not os.path.exists(dst):
                    shutil.copy2(src, dst)
                self.selected_order.append(filename)
                self.rejected.discard(filename)
                # If user pressed "park in reserve" on an unselected clip, park it right away
                if force_include is None:
                    force_include = False
            currently_included = filename not in self.excluded_from_final
            want_include = (not currently_included) if force_include is None else bool(force_include)
            if want_include:
                self.excluded_from_final.discard(filename)
            else:
                self.excluded_from_final.add(filename)
            self._save_ui_state_locked()
            return True, "ok"

    def toggle_reject(self, filename: str, force_state=None):
        with self.lock:
            currently = filename in self.rejected
            want = (not currently) if force_state is None else bool(force_state)
            if want:
                self.rejected.add(filename)
                dst = os.path.join(self.selected_dir, filename)
                if os.path.exists(dst):
                    os.remove(dst)
                self.selected_order = [f for f in self.selected_order if f != filename]
                self.excluded_from_final.discard(filename)
            else:
                self.rejected.discard(filename)
            self._save_ui_state_locked()
            return True, "ok"

    def set_order(self, order_list):
        with self.lock:
            cur_set = set(self.selected_order)
            new_order = [fn for fn in order_list if fn in cur_set]
            for fn in self.selected_order:
                if fn not in new_order:
                    new_order.append(fn)
            self.selected_order = new_order
            self._save_ui_state_locked()
            return True

    def set_trim(self, filename: str, t_in, t_out):
        with self.lock:
            if t_in is None and t_out is None:
                self.trims.pop(filename, None)
            else:
                self.trims[filename] = {"in": round(float(t_in or 0.0), 2), "out": round(float(t_out or 0.0), 2)}
            self._save_ui_state_locked()
            return True

    def get_scene_by_idx(self, idx: int):
        with self.lock:
            for sc in self.scenes:
                if sc["idx"] == idx:
                    return dict(sc)
        return None

    def recrop_clip(self, idx: int, norm_box, t_start=None, t_end=None):
        sc = self.get_scene_by_idx(idx)
        if not sc:
            return False, "Scene not found"
        if not os.path.exists(self.source_vid):
            return False, f"Source OBS recording not found: {self.source_vid}"

        x1, y1, x2, y2 = [max(0.0, min(1.0, float(v))) for v in norm_box]
        if x2 <= x1 + 0.05 or y2 <= y1 + 0.05:
            return False, "Crop box too small"

        px1 = int(round(x1 * SRC_W)) & ~1
        py1 = int(round(y1 * SRC_H)) & ~1
        px2 = int(round(x2 * SRC_W)) & ~1
        py2 = int(round(y2 * SRC_H)) & ~1
        pw = max(160, (px2 - px1) & ~1)
        ph = max(160, (py2 - py1) & ~1)
        if px1 + pw > SRC_W:
            pw = (SRC_W - px1) & ~1
        if py1 + ph > SRC_H:
            ph = (SRC_H - py1) & ~1

        ts0 = float(t_start) if t_start is not None else float(sc["t_start"])
        ts1 = float(t_end) if t_end is not None else float(sc["t_end"])
        dur = max(1.0, ts1 - ts0)

        out_path = os.path.join(self.scenes_dir, sc["filename"])
        tmp_path = out_path + ".tmp.mp4"
        pre_seek = max(0.0, ts0 - 2.5)
        post_seek = ts0 - pre_seek

        fc = (
            f"[0:v]crop={pw}:{ph}:{px1}:{py1},split=2[fg0][bg0];"
            f"[bg0]scale=1920:1080:force_original_aspect_ratio=increase:flags=bilinear,"
            f"crop=1920:1080,"
            f"boxblur=luma_radius=34:luma_power=2:chroma_radius=17:chroma_power=2,"
            f"eq=brightness=-0.06:saturation=0.92,setsar=1[bg];"
            f"[fg0]scale=1920:1080:force_original_aspect_ratio=decrease:flags=lanczos,setsar=1[fg];"
            f"[bg][fg]overlay=(W-w)/2:(H-h)/2:shortest=1,format=yuv420p[vout]"
        )
        cmd = [
            "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
            "-ss", f"{pre_seek:.3f}", "-i", self.source_vid,
            "-ss", f"{post_seek:.3f}", "-t", f"{dur:.3f}",
            "-filter_complex", fc, "-map", "[vout]", "-map", "0:a:0?",
            "-c:v", "h264_nvenc", "-preset", "p4", "-rc", "vbr", "-cq", "20", "-b:v", "0",
            "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", tmp_path,
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0 or not os.path.exists(tmp_path):
            if os.path.exists(tmp_path):
                os.remove(tmp_path)
            return False, res.stderr.strip() or "ffmpeg failed"

        os.replace(tmp_path, out_path)
        with self.lock:
            for item in self.scenes:
                if item["idx"] == idx:
                    item["crop"] = [px1, py1, pw, ph]
                    item["t_start"] = round(ts0, 2)
                    item["t_end"] = round(ts1, 2)
                    item["dur"] = round(dur, 2)
                    break
            self._save_index_locked()
            self.versions[sc["filename"]] = self.versions.get(sc["filename"], 0) + 1
            sel_copy = os.path.join(self.selected_dir, sc["filename"])
            if os.path.exists(sel_copy):
                shutil.copy2(out_path, sel_copy)
        return True, "ok"

    def start_export(self, opts: dict):
        with self.lock:
            if self.export_job["running"]:
                return False, "Export already running"
            sel_fns = [fn for fn in self.selected_order if fn not in self.excluded_from_final]
            if not sel_fns:
                return False, "No active clips included in final export"
            trims = dict(self.trims)
            sc_map = {s["filename"]: dict(s) for s in self.scenes}
            self.export_job = {
                "running": True,
                "progress": 5,
                "status": "Preparing clips...",
                "output_file": None,
                "output_size_mb": 0.0,
                "error": None,
            }

        t = threading.Thread(target=self._run_export, args=(sel_fns, trims, sc_map, opts), daemon=True)
        t.start()
        return True, "started"

    def _set_export(self, **kw):
        with self.lock:
            self.export_job.update(kw)

    def _run_export(self, sel_fns, trims, sc_map, opts):
        tmp_dir = os.path.join(self.exports_dir, f"_tmp_{int(time.time())}")
        os.makedirs(tmp_dir, exist_ok=True)
        try:
            fmt = opts.get("format", "mp4_1080")
            keep_audio = bool(opts.get("audio", True)) and not fmt.startswith("gif")
            xfade = float(opts.get("xfade", 0.0))
            show_titles = bool(opts.get("titles", False))
            max_clip_sec = float(opts.get("max_clip_sec", 0.0))
            out_name = re.sub(r'[\\/:*?"<>|]+', "_", (opts.get("name") or "OStimGTA_Showcase").strip()) or "OStimGTA_Showcase"

            # Resolution & FPS per preset
            if fmt == "mp4_1080":
                ow, oh, ofps, ext = 1920, 1080, 60, "mp4"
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

            # 1. Prepare normalized trimmed intermediate clips
            seg_paths = []
            seg_durs = []
            for i, fn in enumerate(sel_fns):
                self._set_export(progress=int(10 + 45 * i / max(1, len(sel_fns))),
                                 status=f"Preparing clip {i+1}/{len(sel_fns)}: {fn}")
                src = os.path.join(self.scenes_dir, fn)
                sc = sc_map.get(fn, {})
                tr = trims.get(fn)
                t_in = float(tr["in"]) if tr and tr.get("in") is not None else 0.0
                t_out = float(tr["out"]) if tr and tr.get("out") and float(tr["out"]) > t_in else float(sc.get("dur", 10.0))
                dur = max(0.5, t_out - t_in)
                if max_clip_sec > 0.5 and dur > max_clip_sec:
                    dur = max_clip_sec

                seg = os.path.join(tmp_dir, f"seg_{i:03d}.mp4")
                vf_parts = [f"scale={ow}:{oh}:flags=lanczos", f"fps={ofps}", "setsar=1"]
                if show_titles:
                    title = (sc.get("name") or fn).replace("\\", "").replace(":", "\\:").replace("'", "")
                    vf_parts.append(
                        f"drawtext=text='{title}':x=28:y=h-th-24:fontsize={max(16, oh//34)}:"
                        f"fontcolor=white@0.92:box=1:boxcolor=black@0.48:boxborderw=10"
                    )
                vf = ",".join(vf_parts)
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
                    "-ss", f"{t_in:.3f}", "-i", src, "-t", f"{dur:.3f}",
                    "-vf", vf,
                    "-c:v", "h264_nvenc", "-preset", "p4", "-rc", "vbr", "-cq", "17", "-b:v", "0",
                ]
                if keep_audio:
                    cmd += ["-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "192k"]
                else:
                    cmd += ["-an"]
                cmd.append(seg)
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise RuntimeError(f"Clip {fn} failed: {r.stderr.strip()}")
                seg_paths.append(seg)
                seg_durs.append(dur)

            total_dur = sum(seg_durs) - max(0.0, xfade) * max(0, len(seg_durs) - 1)
            self._set_export(progress=60, status=f"Merging {len(seg_paths)} clips ({total_dur:.1f}s)...")

            # 2. Concatenate (with optional xfade) into a master MP4
            master_mp4 = os.path.join(tmp_dir, "master.mp4")
            if len(seg_paths) == 1:
                shutil.copy2(seg_paths[0], master_mp4)
            elif xfade > 0.05:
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
                    raise RuntimeError(f"Crossfade merge failed: {r.stderr.strip()}")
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
                    raise RuntimeError(f"Concat failed: {r.stderr.strip()}")

            # 3. Final encode according to target format
            self._set_export(progress=78, status=f"Encoding final {ext.upper()}...")
            if fmt == "mp4_1080":
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", master_mp4,
                    "-c:v", "h264_nvenc", "-preset", "p5", "-rc", "vbr", "-cq", "19", "-b:v", "0",
                    "-pix_fmt", "yuv420p", "-movflags", "+faststart",
                ]
                cmd += (["-c:a", "copy"] if keep_audio else ["-an"]) + [out_path]
            elif fmt == "mp4_720_25mb":
                # Target <= 23.5 MB cleanly for Discord/Reddit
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
                # High-quality 2-pass palettegen/paletteuse GIF!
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
                    raise RuntimeError(f"Final encode failed: {r.stderr.strip()}")

            sz_mb = round(os.path.getsize(out_path) / (1024 * 1024), 2)
            self._set_export(running=False, progress=100, status="Done!", output_file=out_filename, output_size_mb=sz_mb, error=None)
        except Exception as exc:
            self._set_export(running=False, progress=0, status="Error", error=str(exc))
        finally:
            shutil.rmtree(tmp_dir, ignore_errors=True)


HTML_PAGE = r"""<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8"/>
<title>OStimGTA Scene Selector & Montage Studio</title>
<style>
  :root {
    --bg: #0b0e14; --panel: #131823; --panel2: #192030; --border: #273145;
    --pink: #ec4899; --pink2: #f472b6; --green: #22c55e; --red: #ef4444;
    --blue: #3b82f6; --amber: #f59e0b; --text: #f3f4f6; --muted: #9ca3af;
  }
  * { box-sizing: border-box; }
  html, body { margin: 0; padding: 0; height: 100%; background: var(--bg); color: var(--text); font-family: 'Segoe UI', system-ui, sans-serif; overflow: hidden; }
  .app { display: grid; grid-template-columns: 320px 1fr 340px; grid-template-rows: 52px 1fr; height: 100vh; }
  header {
    grid-column: 1 / 4; background: var(--panel); border-bottom: 1px solid var(--border);
    display: flex; align-items: center; justify-content: space-between; padding: 0 16px;
  }
  .brand { display: flex; align-items: center; gap: 10px; font-weight: 700; font-size: 16px; }
  .dot { width: 10px; height: 10px; border-radius: 50%; background: var(--pink); box-shadow: 0 0 10px var(--pink); }
  .stats { display: flex; gap: 14px; font-size: 13px; color: var(--muted); align-items: center; }
  .pill { background: var(--panel2); border: 1px solid var(--border); padding: 4px 10px; border-radius: 999px; color: var(--text); }
  .pill.green { border-color: #166534; color: #86efac; }
  .pill.pink { border-color: #831843; color: #f9a8d4; }

  /* Left Sidebar */
  .sidebar-left { background: var(--panel); border-right: 1px solid var(--border); display: flex; flex-direction: column; overflow: hidden; }
  .filters { padding: 10px; border-bottom: 1px solid var(--border); display: flex; flex-direction: column; gap: 8px; }
  .search-input {
    width: 100%; padding: 7px 10px; border-radius: 8px; border: 1px solid var(--border);
    background: var(--bg); color: var(--text); font-size: 13px; outline: none;
  }
  .search-input:focus { border-color: var(--pink); }
  .tabs { display: grid; grid-template-columns: repeat(5, 1fr); gap: 3px; }
  .tab {
    background: var(--panel2); border: 1px solid var(--border); color: var(--muted);
    font-size: 10.5px; padding: 5px 2px; border-radius: 6px; cursor: pointer; text-align: center;
  }
  .tab.active { background: rgba(236,72,153,0.2); border-color: var(--pink); color: #fff; font-weight: 600; }
  .scene-list { flex: 1; overflow-y: auto; padding: 6px; }
  .scene-row {
    display: flex; align-items: center; gap: 8px; padding: 8px 9px; border-radius: 8px;
    cursor: pointer; border: 1px solid transparent; margin-bottom: 4px; transition: background .12s;
  }
  .scene-row:hover { background: var(--panel2); }
  .scene-row.active { background: rgba(236,72,153,0.16); border-color: var(--pink); }
  .scene-row.is-sel .idx-badge { background: var(--green); color: #052e16; font-weight: 700; }
  .scene-row.is-res .idx-badge { background: var(--amber); color: #451a03; font-weight: 700; }
  .scene-row.is-res { opacity: 0.78; }
  .scene-row.is-rej { opacity: 0.42; }
  .scene-row.is-rej .idx-badge { background: #7f1d1d; color: #fecaca; }
  .idx-badge {
    min-width: 28px; height: 22px; border-radius: 6px; background: var(--panel2);
    display: flex; align-items: center; justify-content: center; font-size: 11px; color: var(--muted);
  }
  .scene-meta { flex: 1; min-width: 0; }
  .scene-title { font-size: 12.5px; font-weight: 600; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .scene-sub { font-size: 11px; color: var(--muted); display: flex; gap: 6px; }
  .tag-3p { color: #c084fc; font-weight: 700; }
  .tag-trim { color: var(--amber); font-weight: 600; }

  /* Main Stage */
  .stage { display: flex; flex-direction: column; overflow: hidden; padding: 12px 16px; gap: 10px; }
  .stage-header { display: flex; align-items: center; justify-content: space-between; gap: 10px; }
  .stage-title { font-size: 17px; font-weight: 700; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .stage-sub { font-size: 12px; color: var(--muted); }
  .video-wrap {
    flex: 1; min-height: 0; background: #000; border-radius: 12px; border: 1px solid var(--border);
    display: flex; align-items: center; justify-content: center; position: relative; overflow: hidden;
  }
  video { width: 100%; height: 100%; object-fit: contain; outline: none; }
  .status-chip {
    position: absolute; top: 12px; left: 12px; padding: 5px 12px; border-radius: 999px;
    font-size: 12px; font-weight: 700; pointer-events: none; backdrop-filter: blur(6px);
  }
  .status-chip.sel { background: rgba(34,197,94,0.88); color: #052e16; }
  .status-chip.res { background: rgba(245,158,11,0.90); color: #451a03; }
  .status-chip.rej { background: rgba(239,68,68,0.88); color: #fff; }
  button.amber { background: rgba(245,158,11,0.18); border-color: #b45309; color: #fcd34d; }
  button.amber:hover { background: rgba(245,158,11,0.32); }
  .trim-bar {
    display: flex; align-items: center; gap: 8px; background: var(--panel); border: 1px solid var(--border);
    border-radius: 10px; padding: 8px 12px; font-size: 12px; flex-wrap: wrap;
  }
  .controls {
    display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap;
  }
  .btn-group { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
  button {
    background: var(--panel2); color: var(--text); border: 1px solid var(--border);
    padding: 8px 14px; border-radius: 8px; font-size: 13px; font-weight: 600; cursor: pointer;
    transition: all .12s;
  }
  button:hover { border-color: #4b5563; background: #222c40; }
  button.primary { background: var(--pink); border-color: var(--pink); color: #fff; }
  button.primary:hover { background: #db2777; }
  button.green { background: #16a34a; border-color: #16a34a; color: #fff; }
  button.green:hover { background: #15803d; }
  button.danger { background: rgba(239,68,68,0.16); border-color: #991b1b; color: #fca5a5; }
  button.danger:hover { background: rgba(239,68,68,0.3); }
  button.sm { padding: 5px 9px; font-size: 12px; }
  .kbd { background: #0f172a; border: 1px solid #334155; padding: 1px 5px; border-radius: 4px; font-size: 11px; color: #cbd5e1; margin-left: 4px; }
  .hints { font-size: 11.5px; color: var(--muted); display: flex; gap: 12px; flex-wrap: wrap; }

  /* Right Sidebar */
  .sidebar-right { background: var(--panel); border-left: 1px solid var(--border); display: flex; flex-direction: column; overflow: hidden; }
  .sec-hdr { padding: 10px 12px; border-bottom: 1px solid var(--border); font-weight: 700; font-size: 13px; display: flex; justify-content: space-between; align-items: center; }
  .sel-toolbar {
    padding: 7px 10px; border-bottom: 1px solid var(--border); background: #101520;
    display: flex; align-items: center; justify-content: space-between; gap: 6px; font-size: 11.5px;
  }
  .sel-list { flex: 1; overflow-y: auto; padding: 8px; }
  .sel-item {
    display: flex; align-items: center; gap: 6px; padding: 7px 8px; background: var(--panel2);
    border: 1px solid var(--border); border-radius: 8px; margin-bottom: 6px; font-size: 12px;
    cursor: grab; user-select: none; transition: opacity .12s, border-color .12s;
  }
  .sel-item:active { cursor: grabbing; }
  .sel-item.active { border-color: var(--pink); }
  .sel-item.is-reserve { opacity: 0.58; border-style: dashed; border-color: #78350f; background: #161822; }
  .sel-item.dragging { opacity: 0.25; }
  .sel-item.drag-over-top { box-shadow: inset 0 3px 0 0 var(--pink); }
  .sel-item.drag-over-bot { box-shadow: inset 0 -3px 0 0 var(--pink); }
  .drag-handle { color: #64748b; font-size: 13px; letter-spacing: -2px; padding: 0 2px; cursor: grab; }
  .sel-item .name { flex: 1; min-width: 0; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; cursor: pointer; }
  .sel-item .dur { color: var(--muted); font-size: 11px; }
  .icon-btn { padding: 3px 6px; font-size: 11px; border-radius: 5px; }
  .icon-btn.inc { background: rgba(34,197,94,0.18); border-color: #166534; color: #86efac; }
  .icon-btn.exc { background: rgba(245,158,11,0.18); border-color: #92400e; color: #fcd34d; }
  .export-box { border-top: 1px solid var(--border); padding: 12px 14px; background: #101520; display: flex; flex-direction: column; gap: 9px; }
  .form-row { display: flex; align-items: center; justify-content: space-between; gap: 8px; font-size: 12px; }
  .form-row label { color: var(--muted); }
  select, input[type="text"], input[type="number"] {
    background: var(--bg); color: var(--text); border: 1px solid var(--border);
    border-radius: 6px; padding: 5px 8px; font-size: 12px;
  }
  .prog-wrap { background: var(--bg); border: 1px solid var(--border); border-radius: 8px; padding: 8px; font-size: 12px; display: none; }
  .prog-bar { height: 7px; background: #1f2937; border-radius: 4px; overflow: hidden; margin-top: 6px; }
  .prog-fill { height: 100%; background: linear-gradient(90deg, var(--pink), #a855f7); width: 0%; transition: width .25s; }

  /* Modal (Re-Crop & Export Preview) */
  .modal-bg {
    position: fixed; inset: 0; background: rgba(0,0,0,0.82); backdrop-filter: blur(4px);
    display: none; align-items: center; justify-content: center; z-index: 50;
  }
  .modal-bg.open { display: flex; }
  .modal {
    background: var(--panel); border: 1px solid var(--border); border-radius: 14px;
    padding: 16px; max-width: 92vw; max-height: 92vh; display: flex; flex-direction: column; gap: 12px;
  }
  .crop-canvas-wrap { position: relative; display: inline-block; user-select: none; }
  #cropCanvas { max-width: 82vw; max-height: 68vh; border-radius: 8px; border: 1px solid var(--border); cursor: crosshair; display: block; }
</style>
</head>
<body>
<div class="app">
  <header>
    <div class="brand"><span class="dot"></span> OStimGTA Scene Selector &amp; Montage Studio</div>
    <div class="stats">
      <span class="pill" id="statTotal">Всего: 0</span>
      <span class="pill" id="statGood" style="border-color:#92400e; color:#fcd34d;">Хороших: 0</span>
      <span class="pill green" id="statSel">В итог: 0</span>
      <span class="pill pink" id="statDur">Итого: 0.0s</span>
    </div>
  </header>

  <!-- LEFT: All Clips -->
  <aside class="sidebar-left">
    <div class="filters">
      <input id="searchBox" class="search-input" placeholder="Поиск по названию (2P, 3P, Cowgirl...)" />
      <div class="tabs">
        <div class="tab active" data-tab="all">Все</div>
        <div class="tab" data-tab="todo">Новые</div>
        <div class="tab" data-tab="final">В итог</div>
        <div class="tab" data-tab="sel">Хорош.</div>
        <div class="tab" data-tab="rej">Скрыт.</div>
      </div>
    </div>
    <div class="scene-list" id="sceneList"></div>
  </aside>

  <!-- CENTER: Player & Actions -->
  <main class="stage">
    <div class="stage-header">
      <div>
        <div class="stage-title" id="curTitle">Выберите сцену</div>
        <div class="stage-sub" id="curSub"></div>
      </div>
      <div class="btn-group">
        <button class="sm" id="btnSpeed">1.0x</button>
        <button class="sm" id="btnLoop">Loop: ON</button>
        <button class="sm" id="btnRecrop">⛶ Изменить кроп / тайминг</button>
      </div>
    </div>

    <div class="video-wrap">
      <video id="player" controls autoplay loop playsinline></video>
      <div id="statusChip" class="status-chip" style="display:none"></div>
    </div>

    <div class="trim-bar">
      <span>✂ Подрезка для монтажа:</span>
      <button class="sm" id="btnSetIn">Начало <span class="kbd">[</span></button>
      <button class="sm" id="btnSetOut">Конец <span class="kbd">]</span></button>
      <button class="sm" id="btnClearTrim">Сброс</button>
      <span id="trimInfo" style="color:var(--amber); font-weight:600; margin-left:6px;">Весь клип</span>
    </div>

    <div class="controls">
      <div class="btn-group">
        <button id="btnPrev">← Пред <span class="kbd">A</span></button>
        <button id="btnNext">След → <span class="kbd">D</span></button>
      </div>
      <div class="btn-group">
        <button class="danger" id="btnReject">✕ Отбраковать <span class="kbd">X</span></button>
        <button class="amber" id="btnReserve">★ В запас <span class="kbd">H</span></button>
        <button class="green" id="btnSelect">✓ В SELECTED <span class="kbd">S</span></button>
      </div>
    </div>

    <div class="hints">
      <span><span class="kbd">Space</span> Пауза</span>
      <span><span class="kbd">A</span>/<span class="kbd">D</span> или <span class="kbd">←</span>/<span class="kbd">→</span> Навигация</span>
      <span><span class="kbd">S</span> Хороший (в итог)</span>
      <span><span class="kbd">H</span> Хороший в запас (скрыть из итога)</span>
      <span><span class="kbd">X</span> Отбраковать</span>
      <span><span class="kbd">[</span> / <span class="kbd">]</span> Отрезок</span>
    </div>
  </main>

  <!-- RIGHT: Selected Playlist & Export -->
  <aside class="sidebar-right">
    <div class="sec-hdr">
      <span>Хорошие (SELECTED\)</span>
      <span id="selCountRight" style="color:var(--green)">0 / 0</span>
    </div>
    <div class="sel-toolbar">
      <select id="selSort" style="padding:3px 6px; font-size:11.5px;">
        <option value="">⇅ Сортировать...</option>
        <option value="active_first">В итог наверх</option>
        <option value="dur_asc">По длительности ↑</option>
        <option value="dur_desc">По длительности ↓</option>
        <option value="name_asc">По названию A→Z</option>
        <option value="idx_asc">По номеру #</option>
      </select>
      <label style="color:var(--muted); cursor:pointer; display:flex; align-items:center; gap:4px; white-space:nowrap;">
        <input type="checkbox" id="chkHideReserve"/> Скрыть запас
      </label>
    </div>
    <div class="sel-list" id="selList"></div>

    <div class="export-box">
      <div style="font-weight:700; font-size:13px;">Сборка ролика / GIF</div>
      <div class="form-row">
        <label>Формат</label>
        <select id="expFmt">
          <option value="mp4_1080">MP4 1080p60 (макс. качество)</option>
          <option value="mp4_720_25mb">MP4 720p60 (&lt;25 МБ Discord/Reddit)</option>
          <option value="gif_720">GIF 720p 20fps (LoversLab/F95)</option>
          <option value="gif_540">GIF 540p 18fps (лёгкий)</option>
          <option value="webm_1080">WebM VP9 1080p60</option>
        </select>
      </div>
      <div class="form-row">
        <label>Переход</label>
        <select id="expXfade">
          <option value="0">Жёсткая склейка (0s)</option>
          <option value="0.25" selected>Плавный fade (0.25s)</option>
          <option value="0.5">Длинный fade (0.5s)</option>
        </select>
      </div>
      <div class="form-row">
        <label>Макс. сек / клип (0=весь)</label>
        <input id="expMaxSec" type="number" min="0" max="60" step="0.5" value="0" style="width:74px"/>
      </div>
      <div class="form-row">
        <label><input type="checkbox" id="expAudio" checked/> Со звуком</label>
        <label><input type="checkbox" id="expTitles"/> Подпись сцены</label>
      </div>
      <div class="form-row">
        <label>Имя</label>
        <input id="expName" type="text" value="OStimGTA_v2_Promo" style="width:185px"/>
      </div>
      <button class="primary" id="btnExport">⚡ Собрать из выбранных</button>
      <div class="prog-wrap" id="progWrap">
        <div id="progText">Готовлю...</div>
        <div class="prog-bar"><div class="prog-fill" id="progFill"></div></div>
        <div id="exportDoneLinks" style="margin-top:8px; display:none;"></div>
      </div>
    </div>
  </aside>
</div>

<!-- Re-Crop Modal -->
<div class="modal-bg" id="cropModal">
  <div class="modal">
    <div style="display:flex; justify-content:space-between; align-items:center;">
      <strong id="cropModalTitle">Редактор кропа и тайминга (исходник 2560×1440)</strong>
      <button class="sm" id="btnCloseCrop">✕ Закрыть</button>
    </div>
    <div style="font-size:12px; color:var(--muted);">Тяните за <b>края или углы</b> зелёной рамки, чтобы подправить границы, или за <b>середину</b>, чтобы подвинуть рамку целиком (красный пунктир — зоны меню/HUD).</div>
    <div class="crop-canvas-wrap">
      <canvas id="cropCanvas" width="1280" height="720"></canvas>
    </div>
    <div style="display:flex; align-items:center; justify-content:space-between; gap:12px; flex-wrap:wrap;">
      <div style="display:flex; gap:10px; align-items:center; font-size:12px;">
        <label>Начало в исходнике (сек): <input id="rcStart" type="number" step="0.2" style="width:85px"/></label>
        <label>Конец (сек): <input id="rcEnd" type="number" step="0.2" style="width:85px"/></label>
        <span id="rcBoxInfo" style="color:var(--green)"></span>
      </div>
      <div style="display:flex; gap:8px;">
        <button class="sm" id="btnResetCrop">Сбросить</button>
        <button class="primary" id="btnApplyCrop">⚡ Перерендерить клип (NVENC)</button>
      </div>
    </div>
  </div>
</div>

<!-- Export Preview Modal -->
<div class="modal-bg" id="previewModal">
  <div class="modal" style="width:860px;">
    <div style="display:flex; justify-content:space-between; align-items:center;">
      <strong id="prevTitle">Готовый экспорт</strong>
      <button class="sm" id="btnClosePrev">✕ Закрыть</button>
    </div>
    <div id="prevBody" style="background:#000; border-radius:10px; overflow:hidden; max-height:70vh; display:flex; justify-content:center;"></div>
    <div id="prevPath" style="font-size:12px; color:var(--muted);"></div>
  </div>
</div>

<script>
let STATE = null;
let CUR_FN = null;
let FILTER_TAB = 'all';
let SPEEDS = [1.0, 1.5, 2.0, 0.5];
let SPEED_IDX = 0;

const player = document.getElementById('player');

async function api(url, body=null) {
  const opts = body ? { method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify(body) } : {};
  const r = await fetch(url, opts);
  return await r.json();
}

function fmtSec(s) {
  const m = Math.floor(s / 60);
  const rem = (s % 60).toFixed(1).padStart(4, '0');
  return `${m}:${rem}`;
}

function getClipDur(sc) {
  const tr = STATE.trims[sc.filename];
  if (tr && tr.out > tr.in) return tr.out - tr.in;
  return sc.dur;
}

function filteredScenes() {
  if (!STATE) return [];
  const q = document.getElementById('searchBox').value.trim().toLowerCase();
  const selSet = new Set(STATE.selected_order);
  const excSet = new Set(STATE.excluded_from_final || []);
  const rejSet = new Set(STATE.rejected);
  return STATE.scenes.filter(sc => {
    if (FILTER_TAB === 'sel' && !selSet.has(sc.filename)) return false;
    if (FILTER_TAB === 'final' && (!selSet.has(sc.filename) || excSet.has(sc.filename))) return false;
    if (FILTER_TAB === 'rej' && !rejSet.has(sc.filename)) return false;
    if (FILTER_TAB === 'todo' && (selSet.has(sc.filename) || rejSet.has(sc.filename))) return false;
    if (q) {
      const hay = `${sc.idx} ${sc.name} ${sc.pack} ${sc.actors}p ${sc.filename}`.toLowerCase();
      for (const tok of q.split(/\s+/)) if (!hay.includes(tok)) return false;
    }
    return true;
  });
}

let DRAG_FN = null;

function renderLists() {
  const selSet = new Set(STATE.selected_order);
  const excSet = new Set(STATE.excluded_from_final || []);
  const rejSet = new Set(STATE.rejected);
  const scMap = Object.fromEntries(STATE.scenes.map(s => [s.filename, s]));

  const finalList = STATE.selected_order.filter(fn => !excSet.has(fn));
  const totalDur = finalList.reduce((acc, fn) => acc + (scMap[fn] ? getClipDur(scMap[fn]) : 0), 0);

  // Header stats
  document.getElementById('statTotal').textContent = `Всего: ${STATE.scenes.length}`;
  document.getElementById('statGood').textContent = `Хороших: ${STATE.selected_order.length}`;
  document.getElementById('statSel').textContent = `В итог: ${finalList.length}`;
  document.getElementById('selCountRight').textContent = `${finalList.length} в итог / ${STATE.selected_order.length}`;
  document.getElementById('statDur').textContent = `Итого: ${fmtSec(totalDur)}`;

  // Left list
  const listEl = document.getElementById('sceneList');
  listEl.innerHTML = '';
  const items = filteredScenes();
  for (const sc of items) {
    const row = document.createElement('div');
    const isSel = selSet.has(sc.filename);
    const isRes = isSel && excSet.has(sc.filename);
    const isFinal = isSel && !isRes;
    const isRej = rejSet.has(sc.filename);
    row.className = 'scene-row' + (sc.filename === CUR_FN ? ' active' : '') + (isFinal ? ' is-sel' : '') + (isRes ? ' is-res' : '') + (isRej ? ' is-rej' : '');
    const tr = STATE.trims[sc.filename];
    const trimTag = tr ? `<span class="tag-trim">✂ ${tr.in.toFixed(1)}-${tr.out.toFixed(1)}s</span>` : '';
    const resTag = isRes ? `<span style="color:var(--amber);">запас</span>` : '';
    row.innerHTML = `
      <div class="idx-badge">${isFinal ? '✓' : (isRes ? '★' : String(sc.idx).padStart(2,'0'))}</div>
      <div class="scene-meta">
        <div class="scene-title">${sc.name}</div>
        <div class="scene-sub">
          <span class="${sc.actors >= 3 ? 'tag-3p' : ''}">${sc.actors}P</span>
          <span>${sc.dur.toFixed(1)}s</span>
          ${resTag}
          ${trimTag}
        </div>
      </div>
    `;
    row.onclick = () => selectClip(sc.filename);
    listEl.appendChild(row);
  }

  // Right selected playlist (with drag-and-drop & hide-reserve filter)
  const selEl = document.getElementById('selList');
  selEl.innerHTML = '';
  const hideRes = document.getElementById('chkHideReserve').checked;
  const visibleSel = STATE.selected_order.filter(fn => !(hideRes && excSet.has(fn)));
  if (!visibleSel.length) {
    selEl.innerHTML = `<div style="color:var(--muted); font-size:12px; padding:12px; text-align:center;">${
      STATE.selected_order.length
        ? 'Все хорошие клипы сейчас в запасе (снимите галочку «Скрыть запас»).'
        : 'Пока ничего не выбрано.<br/>Жмите <b>S</b> на понравившихся сценах.'
    }</div>`;
  } else {
    let finalNum = 0;
    visibleSel.forEach(fn => {
      const sc = scMap[fn];
      if (!sc) return;
      const isRes = excSet.has(fn);
      if (!isRes) finalNum++;
      const div = document.createElement('div');
      div.className = 'sel-item' + (fn === CUR_FN ? ' active' : '') + (isRes ? ' is-reserve' : '');
      div.draggable = true;
      div.dataset.fn = fn;
      div.innerHTML = `
        <span class="drag-handle" title="Перетащите мышкой">⋮⋮</span>
        <button class="icon-btn ${isRes ? 'exc' : 'inc'}" title="${isRes ? 'В запасе (нажмите чтобы вернуть в итог)' : 'Войдёт в итог (нажмите чтобы скрыть в запас)'}">${isRes ? '★' : '✓'}</button>
        <span style="color:var(--muted); font-size:11px; min-width:18px;">${isRes ? '—' : (finalNum + '.')}</span>
        <span class="name" title="${sc.name}${isRes ? ' (в запасе)' : ''}">${sc.name}</span>
        <span class="dur">${getClipDur(sc).toFixed(1)}s</span>
        <button class="icon-btn" title="Убрать из хороших (SELECTED\\)" style="color:#fca5a5;">✕</button>
      `;
      div.querySelector('.name').onclick = () => selectClip(fn);
      const btns = div.querySelectorAll('button');
      btns[0].onclick = (e) => { e.stopPropagation(); toggleFinal(fn, null, false); };
      btns[1].onclick = (e) => { e.stopPropagation(); toggleSel(fn, false, false); };

      // Mouse drag & drop reordering
      div.addEventListener('dragstart', e => {
        DRAG_FN = fn;
        div.classList.add('dragging');
        e.dataTransfer.effectAllowed = 'move';
        e.dataTransfer.setData('text/plain', fn);
      });
      div.addEventListener('dragend', () => {
        DRAG_FN = null;
        div.classList.remove('dragging');
        selEl.querySelectorAll('.sel-item').forEach(el => el.classList.remove('drag-over-top', 'drag-over-bot'));
      });
      div.addEventListener('dragover', e => {
        if (!DRAG_FN || DRAG_FN === fn) return;
        e.preventDefault();
        e.dataTransfer.dropEffect = 'move';
        const r = div.getBoundingClientRect();
        const topHalf = (e.clientY - r.top) < r.height / 2;
        div.classList.toggle('drag-over-top', topHalf);
        div.classList.toggle('drag-over-bot', !topHalf);
      });
      div.addEventListener('dragleave', () => {
        div.classList.remove('drag-over-top', 'drag-over-bot');
      });
      div.addEventListener('drop', async e => {
        e.preventDefault();
        const fromFn = DRAG_FN || e.dataTransfer.getData('text/plain');
        const r = div.getBoundingClientRect();
        const insertBefore = (e.clientY - r.top) < r.height / 2;
        div.classList.remove('drag-over-top', 'drag-over-bot');
        if (!fromFn || fromFn === fn) return;
        const arr = STATE.selected_order.filter(x => x !== fromFn);
        let tgtIdx = arr.indexOf(fn);
        if (tgtIdx < 0) return;
        if (!insertBefore) tgtIdx += 1;
        arr.splice(tgtIdx, 0, fromFn);
        await api('/api/reorder', { order: arr });
        await refreshState();
      });

      selEl.appendChild(div);
    });
  }
  updateCurrentUi();
}

function updateCurrentUi() {
  if (!STATE || !CUR_FN) return;
  const sc = STATE.scenes.find(s => s.filename === CUR_FN);
  if (!sc) return;
  const isSel = STATE.selected_order.includes(CUR_FN);
  const isRes = isSel && (STATE.excluded_from_final || []).includes(CUR_FN);
  const isRej = STATE.rejected.includes(CUR_FN);

  document.getElementById('curTitle').textContent = `#${String(sc.idx).padStart(2,'0')} — ${sc.name}`;
  document.getElementById('curSub').textContent = `${sc.actors}P • ${sc.pack} • ${sc.dur.toFixed(1)}s • исходник ${fmtSec(sc.t_start)}–${fmtSec(sc.t_end)} • кроп ${sc.crop[2]}×${sc.crop[3]}`;

  const chip = document.getElementById('statusChip');
  if (isSel && !isRes) { chip.style.display = 'block'; chip.className = 'status-chip sel'; chip.textContent = '✓ ХОРОШИЙ — ВОЙДЁТ В ИТОГ'; }
  else if (isRes) { chip.style.display = 'block'; chip.className = 'status-chip res'; chip.textContent = '★ ХОРОШИЙ (В ЗАПАСЕ — НЕ В ИТОГ)'; }
  else if (isRej) { chip.style.display = 'block'; chip.className = 'status-chip rej'; chip.textContent = '✕ ОТБРАКОВАНО'; }
  else { chip.style.display = 'none'; }

  const btnSel = document.getElementById('btnSelect');
  btnSel.innerHTML = isSel ? '✕ Убрать из SELECTED <span class="kbd">S</span>' : '✓ В SELECTED <span class="kbd">S</span>';
  btnSel.className = isSel ? '' : 'green';

  const btnRes = document.getElementById('btnReserve');
  btnRes.innerHTML = isRes ? '✓ Вернуть в итог <span class="kbd">H</span>' : '★ В запас (не в итог) <span class="kbd">H</span>';
  btnRes.className = isRes ? 'green' : 'amber';

  const tr = STATE.trims[CUR_FN];
  document.getElementById('trimInfo').textContent = tr
    ? `Отрезок: ${tr.in.toFixed(2)}s → ${tr.out.toFixed(2)}s (${(tr.out - tr.in).toFixed(2)}s)`
    : `Весь клип (${sc.dur.toFixed(1)}s)`;
}

function selectClip(fn, forceReload=false) {
  if (!fn) return;
  const changed = (CUR_FN !== fn) || forceReload;
  CUR_FN = fn;
  if (changed) {
    const v = (STATE.versions && STATE.versions[fn]) || 0;
    player.src = `/video/${encodeURIComponent(fn)}?v=${v}`;
    player.playbackRate = SPEEDS[SPEED_IDX];
    const tr = STATE.trims[fn];
    player.onloadedmetadata = () => {
      if (tr && tr.in > 0) player.currentTime = tr.in;
    };
    player.play().catch(()=>{});
  }
  renderLists();
  const activeRow = document.querySelector('.scene-row.active');
  if (activeRow) activeRow.scrollIntoView({ block: 'nearest' });
}

// Loop within trim bounds when trim is set
player.addEventListener('timeupdate', () => {
  if (!STATE || !CUR_FN) return;
  const tr = STATE.trims[CUR_FN];
  if (tr && tr.out > tr.in && player.currentTime >= tr.out) {
    player.currentTime = tr.in;
  }
});

function stepClip(delta) {
  const items = filteredScenes();
  if (!items.length) return;
  const i = items.findIndex(s => s.filename === CUR_FN);
  const nxt = i < 0 ? 0 : (i + delta + items.length) % items.length;
  selectClip(items[nxt].filename);
}

async function toggleSel(fn, force=null, advance=false) {
  if (!fn) return;
  const itemsBefore = filteredScenes();
  const curIdx = itemsBefore.findIndex(s => s.filename === fn);
  await api('/api/toggle', { filename: fn, state: force });
  await refreshState();
  if (advance) {
    const itemsAfter = filteredScenes();
    if (itemsAfter.length) {
      const nxtIdx = Math.min(curIdx + (itemsAfter.length === itemsBefore.length ? 1 : 0), itemsAfter.length - 1);
      selectClip(itemsAfter[Math.max(0, nxtIdx)].filename);
    }
  }
}

async function toggleRej(fn, force=null, advance=false) {
  if (!fn) return;
  const itemsBefore = filteredScenes();
  const curIdx = itemsBefore.findIndex(s => s.filename === fn);
  await api('/api/reject', { filename: fn, state: force });
  await refreshState();
  if (advance) {
    const itemsAfter = filteredScenes();
    if (itemsAfter.length) {
      const nxtIdx = Math.min(curIdx + (itemsAfter.length === itemsBefore.length ? 1 : 0), itemsAfter.length - 1);
      selectClip(itemsAfter[Math.max(0, nxtIdx)].filename);
    }
  }
}

async function toggleFinal(fn, forceInclude=null, advance=false) {
  if (!fn) return;
  const itemsBefore = filteredScenes();
  const curIdx = itemsBefore.findIndex(s => s.filename === fn);
  await api('/api/toggle_final', { filename: fn, include: forceInclude });
  await refreshState();
  if (advance) {
    const itemsAfter = filteredScenes();
    if (itemsAfter.length) {
      const nxtIdx = Math.min(curIdx + (itemsAfter.length === itemsBefore.length ? 1 : 0), itemsAfter.length - 1);
      selectClip(itemsAfter[Math.max(0, nxtIdx)].filename);
    }
  }
}

async function applySort(mode) {
  if (!mode || !STATE) return;
  const scMap = Object.fromEntries(STATE.scenes.map(s => [s.filename, s]));
  const excSet = new Set(STATE.excluded_from_final || []);
  const arr = [...STATE.selected_order];
  if (mode === 'active_first') {
    arr.sort((a, b) => (excSet.has(a) ? 1 : 0) - (excSet.has(b) ? 1 : 0));
  } else if (mode === 'dur_asc') {
    arr.sort((a, b) => (scMap[a] ? getClipDur(scMap[a]) : 0) - (scMap[b] ? getClipDur(scMap[b]) : 0));
  } else if (mode === 'dur_desc') {
    arr.sort((a, b) => (scMap[b] ? getClipDur(scMap[b]) : 0) - (scMap[a] ? getClipDur(scMap[a]) : 0));
  } else if (mode === 'name_asc') {
    arr.sort((a, b) => ((scMap[a] && scMap[a].name) || a).localeCompare((scMap[b] && scMap[b].name) || b));
  } else if (mode === 'idx_asc') {
    arr.sort((a, b) => ((scMap[a] && scMap[a].idx) || 0) - ((scMap[b] && scMap[b].idx) || 0));
  }
  await api('/api/reorder', { order: arr });
  document.getElementById('selSort').value = '';
  await refreshState();
}

async function moveSelected(index, delta) {
  const arr = [...STATE.selected_order];
  const j = index + delta;
  if (j < 0 || j >= arr.length) return;
  [arr[index], arr[j]] = [arr[j], arr[index]];
  await api('/api/reorder', { order: arr });
  await refreshState();
}

async function setTrimPoint(which) {
  if (!CUR_FN) return;
  const sc = STATE.scenes.find(s => s.filename === CUR_FN);
  if (!sc) return;
  const cur = player.currentTime || 0;
  const prev = STATE.trims[CUR_FN] || { in: 0, out: sc.dur };
  let tIn = which === 'in' ? cur : prev.in;
  let tOut = which === 'out' ? cur : prev.out;
  if (tOut <= tIn + 0.3) {
    if (which === 'in') tOut = Math.min(sc.dur, tIn + 2.0);
    else tIn = Math.max(0, tOut - 2.0);
  }
  await api('/api/trim', { filename: CUR_FN, in: tIn, out: tOut });
  await refreshState();
}

async function clearTrim() {
  if (!CUR_FN) return;
  await api('/api/trim', { filename: CUR_FN, in: null, out: null });
  await refreshState();
}

async function refreshState() {
  STATE = await api('/api/state');
  renderLists();
}

// ---- Interactive Re-Crop Canvas (drag edges, corners, or move box!) ----
const cropModal = document.getElementById('cropModal');
const cropCanvas = document.getElementById('cropCanvas');
const ctx = cropCanvas.getContext('2d');
let cropImg = null;
let cropRect = [0.32, 0.05, 0.73, 0.94];
let dragMode = null;   // 'move' | 'n' | 's' | 'w' | 'e' | 'nw' | 'ne' | 'sw' | 'se' | 'new'
let dragOrigin = null; // [mx, my]
let rectOrigin = null; // [x1, y1, x2, y2]
let cropScene = null;

function hitTestCrop(nx, ny) {
  const [x1, y1, x2, y2] = cropRect;
  const ex = 14 / cropCanvas.clientWidth;
  const ey = 14 / cropCanvas.clientHeight;
  const nearL = Math.abs(nx - x1) <= ex && ny >= y1 - ey && ny <= y2 + ey;
  const nearR = Math.abs(nx - x2) <= ex && ny >= y1 - ey && ny <= y2 + ey;
  const nearT = Math.abs(ny - y1) <= ey && nx >= x1 - ex && nx <= x2 + ex;
  const nearB = Math.abs(ny - y2) <= ey && nx >= x1 - ex && nx <= x2 + ex;
  if (nearT && nearL) return 'nw';
  if (nearT && nearR) return 'ne';
  if (nearB && nearL) return 'sw';
  if (nearB && nearR) return 'se';
  if (nearT) return 'n';
  if (nearB) return 's';
  if (nearL) return 'w';
  if (nearR) return 'e';
  if (nx > x1 && nx < x2 && ny > y1 && ny < y2) return 'move';
  return 'new';
}

const MODE_CURSORS = {
  nw: 'nwse-resize', se: 'nwse-resize', ne: 'nesw-resize', sw: 'nesw-resize',
  n: 'ns-resize', s: 'ns-resize', w: 'ew-resize', e: 'ew-resize',
  move: 'move', new: 'crosshair',
};

function drawCropOverlay() {
  if (!cropImg) return;
  const cw = cropCanvas.width, ch = cropCanvas.height;
  ctx.clearRect(0, 0, cw, ch);
  ctx.drawImage(cropImg, 0, 0, cw, ch);
  const [x1, y1, x2, y2] = cropRect;
  const rx = x1 * cw, ry = y1 * ch;
  const rw = (x2 - x1) * cw, rh = (y2 - y1) * ch;

  // Dim outside crop
  ctx.fillStyle = 'rgba(0,0,0,0.52)';
  ctx.fillRect(0, 0, cw, ry);
  ctx.fillRect(0, ry + rh, cw, ch - (ry + rh));
  ctx.fillRect(0, ry, rx, rh);
  ctx.fillRect(rx + rw, ry, cw - (rx + rw), rh);

  // Subtle dashed red UI-danger guides (left menu, top-right HUD, bottom bar)
  ctx.save();
  ctx.strokeStyle = 'rgba(239,68,68,0.45)';
  ctx.lineWidth = 1.5;
  ctx.setLineDash([5, 5]);
  ctx.strokeRect(0, 0, 0.320 * cw, 0.585 * ch);
  ctx.strokeRect(0.734 * cw, 0, 0.266 * cw, 0.205 * ch);
  ctx.strokeRect(0, 0.950 * ch, cw, 0.050 * ch);
  ctx.restore();

  // Bright green crop border + rule-of-thirds faint lines
  ctx.strokeStyle = '#22c55e';
  ctx.lineWidth = 2.5;
  ctx.strokeRect(rx, ry, rw, rh);

  ctx.save();
  ctx.strokeStyle = 'rgba(255,255,255,0.22)';
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.moveTo(rx + rw / 3, ry); ctx.lineTo(rx + rw / 3, ry + rh);
  ctx.moveTo(rx + 2 * rw / 3, ry); ctx.lineTo(rx + 2 * rw / 3, ry + rh);
  ctx.moveTo(rx, ry + rh / 3); ctx.lineTo(rx + rw, ry + rh / 3);
  ctx.moveTo(rx, ry + 2 * rh / 3); ctx.lineTo(rx + rw, ry + 2 * rh / 3);
  ctx.stroke();
  ctx.restore();

  // Draw 8 resize handles (4 corners + 4 edge midpoints)
  const hs = 9;
  const pts = [
    [rx, ry], [rx + rw, ry], [rx, ry + rh], [rx + rw, ry + rh],
    [rx + rw / 2, ry], [rx + rw / 2, ry + rh], [rx, ry + rh / 2], [rx + rw, ry + rh / 2],
  ];
  ctx.fillStyle = '#22c55e';
  ctx.strokeStyle = '#052e16';
  ctx.lineWidth = 1.5;
  for (const [px, py] of pts) {
    ctx.fillRect(px - hs / 2, py - hs / 2, hs, hs);
    ctx.strokeRect(px - hs / 2, py - hs / 2, hs, hs);
  }

  const pw = Math.round((x2 - x1) * STATE.src_w);
  const ph = Math.round((y2 - y1) * STATE.src_h);
  document.getElementById('rcBoxInfo').textContent = `Кроп: ${pw}×${ph}`;
}

async function openRecrop() {
  if (!CUR_FN) return;
  const sc = STATE.scenes.find(s => s.filename === CUR_FN);
  if (!sc) return;
  cropScene = sc;
  document.getElementById('cropModalTitle').textContent = `Кроп & тайминг: #${sc.idx} ${sc.name}`;
  document.getElementById('rcStart').value = sc.t_start;
  document.getElementById('rcEnd').value = sc.t_end;
  const [cx, cy, cw, ch] = sc.crop;
  cropRect = [cx / STATE.src_w, cy / STATE.src_h, (cx + cw) / STATE.src_w, (cy + ch) / STATE.src_h];
  cropImg = new Image();
  cropImg.onload = () => { drawCropOverlay(); };
  cropImg.src = `/api/source_frame/${sc.idx}?t=${Date.now()}`;
  cropModal.classList.add('open');
}

cropCanvas.addEventListener('mousedown', e => {
  const r = cropCanvas.getBoundingClientRect();
  const nx = Math.max(0, Math.min(1, (e.clientX - r.left) / r.width));
  const ny = Math.max(0, Math.min(1, (e.clientY - r.top) / r.height));
  dragMode = hitTestCrop(nx, ny);
  dragOrigin = [nx, ny];
  rectOrigin = [...cropRect];
});
window.addEventListener('mousemove', e => {
  const r = cropCanvas.getBoundingClientRect();
  const nx = Math.max(0, Math.min(1, (e.clientX - r.left) / r.width));
  const ny = Math.max(0, Math.min(1, (e.clientY - r.top) / r.height));
  if (!dragMode) {
    if (cropModal.classList.contains('open') && e.target === cropCanvas) {
      cropCanvas.style.cursor = MODE_CURSORS[hitTestCrop(nx, ny)] || 'crosshair';
    }
    return;
  }
  const dx = nx - dragOrigin[0];
  const dy = ny - dragOrigin[1];
  let [x1, y1, x2, y2] = rectOrigin;
  const minW = 0.08, minH = 0.08;
  if (dragMode === 'move') {
    const w = x2 - x1, h = y2 - y1;
    x1 = Math.max(0, Math.min(1 - w, x1 + dx));
    y1 = Math.max(0, Math.min(1 - h, y1 + dy));
    x2 = x1 + w; y2 = y1 + h;
  } else if (dragMode === 'new') {
    x1 = Math.min(dragOrigin[0], nx); x2 = Math.max(dragOrigin[0], nx);
    y1 = Math.min(dragOrigin[1], ny); y2 = Math.max(dragOrigin[1], ny);
  } else {
    if (dragMode.includes('w')) x1 = Math.max(0, Math.min(x2 - minW, x1 + dx));
    if (dragMode.includes('e')) x2 = Math.min(1, Math.max(x1 + minW, x2 + dx));
    if (dragMode.includes('n')) y1 = Math.max(0, Math.min(y2 - minH, y1 + dy));
    if (dragMode.includes('s')) y2 = Math.min(1, Math.max(y1 + minH, y2 + dy));
  }
  cropRect = [x1, y1, x2, y2];
  drawCropOverlay();
});
window.addEventListener('mouseup', () => { dragMode = null; dragOrigin = null; rectOrigin = null; });

document.getElementById('btnCloseCrop').onclick = () => cropModal.classList.remove('open');
document.getElementById('btnResetCrop').onclick = () => {
  if (!cropScene) return;
  const [cx, cy, cw, ch] = cropScene.crop;
  cropRect = [cx / STATE.src_w, cy / STATE.src_h, (cx + cw) / STATE.src_w, (cy + ch) / STATE.src_h];
  drawCropOverlay();
};
document.getElementById('btnApplyCrop').onclick = async () => {
  if (!cropScene) return;
  const btn = document.getElementById('btnApplyCrop');
  btn.disabled = true; btn.textContent = 'Рендерю через NVENC...';
  const res = await api('/api/recrop', {
    idx: cropScene.idx,
    box: cropRect,
    t_start: parseFloat(document.getElementById('rcStart').value),
    t_end: parseFloat(document.getElementById('rcEnd').value),
  });
  btn.disabled = false; btn.textContent = '⚡ Перерендерить клип (NVENC)';
  if (!res.ok) { alert('Ошибка: ' + res.error); return; }
  cropModal.classList.remove('open');
  await refreshState();
  selectClip(cropScene.filename, true);
};

// ---- Export ----
let pollTimer = null;
async function startExport() {
  const opts = {
    format: document.getElementById('expFmt').value,
    xfade: parseFloat(document.getElementById('expXfade').value),
    max_clip_sec: parseFloat(document.getElementById('expMaxSec').value) || 0,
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
      links.innerHTML = `<button class="green sm" onclick="openPreview('${job.output_file}', ${job.output_size_mb})">▶ Посмотреть (${job.output_size_mb} МБ)</button>`;
    }
  }
}

window.openPreview = function(fn, mb) {
  document.getElementById('prevTitle').textContent = `${fn} (${mb} МБ)`;
  document.getElementById('prevPath').textContent = `Файл сохранён в: ${STATE.exports_dir}\\${fn}`;
  const body = document.getElementById('prevBody');
  if (fn.endsWith('.gif')) {
    body.innerHTML = `<img src="/export/${encodeURIComponent(fn)}" style="max-width:100%; max-height:68vh;"/>`;
  } else {
    body.innerHTML = `<video src="/export/${encodeURIComponent(fn)}" controls autoplay loop style="width:100%; max-height:68vh;"></video>`;
  }
  document.getElementById('previewModal').classList.add('open');
};
document.getElementById('btnClosePrev').onclick = () => {
  document.getElementById('prevBody').innerHTML = '';
  document.getElementById('previewModal').classList.remove('open');
};

// Wire buttons
document.getElementById('btnPrev').onclick = () => stepClip(-1);
document.getElementById('btnNext').onclick = () => stepClip(1);
document.getElementById('btnSelect').onclick = () => toggleSel(CUR_FN, null, !STATE.selected_order.includes(CUR_FN));
document.getElementById('btnReserve').onclick = () => toggleFinal(CUR_FN, null, FILTER_TAB === 'final');
document.getElementById('btnReject').onclick = () => toggleRej(CUR_FN, true, true);
document.getElementById('chkHideReserve').onchange = renderLists;
document.getElementById('selSort').onchange = (e) => applySort(e.target.value);
document.getElementById('btnSetIn').onclick = () => setTrimPoint('in');
document.getElementById('btnSetOut').onclick = () => setTrimPoint('out');
document.getElementById('btnClearTrim').onclick = clearTrim;
document.getElementById('btnRecrop').onclick = openRecrop;
document.getElementById('btnExport').onclick = startExport;
document.getElementById('btnSpeed').onclick = () => {
  SPEED_IDX = (SPEED_IDX + 1) % SPEEDS.length;
  player.playbackRate = SPEEDS[SPEED_IDX];
  document.getElementById('btnSpeed').textContent = SPEEDS[SPEED_IDX].toFixed(1) + 'x';
};
document.getElementById('btnLoop').onclick = () => {
  player.loop = !player.loop;
  document.getElementById('btnLoop').textContent = 'Loop: ' + (player.loop ? 'ON' : 'OFF');
};
document.getElementById('searchBox').oninput = renderLists;
document.querySelectorAll('.tab').forEach(t => {
  t.onclick = () => {
    document.querySelectorAll('.tab').forEach(x => x.classList.remove('active'));
    t.classList.add('active');
    FILTER_TAB = t.dataset.tab;
    renderLists();
  };
});

// Keyboard shortcuts
document.addEventListener('keydown', e => {
  if (e.target.tagName === 'INPUT' || e.target.tagName === 'SELECT' || cropModal.classList.contains('open')) return;
  if (e.code === 'Space') { e.preventDefault(); player.paused ? player.play() : player.pause(); }
  else if (e.key === 'a' || e.key === 'A' || e.key === 'ф' || e.key === 'Ф' || e.key === 'ArrowLeft') { e.preventDefault(); stepClip(-1); }
  else if (e.key === 'd' || e.key === 'D' || e.key === 'в' || e.key === 'В' || e.key === 'ArrowRight') { e.preventDefault(); stepClip(1); }
  else if (e.key === 's' || e.key === 'S' || e.key === 'ы' || e.key === 'Ы') { e.preventDefault(); toggleSel(CUR_FN, null, !STATE.selected_order.includes(CUR_FN)); }
  else if (e.key === 'h' || e.key === 'H' || e.key === 'р' || e.key === 'Р') { e.preventDefault(); toggleFinal(CUR_FN, null, FILTER_TAB === 'final'); }
  else if (e.key === 'x' || e.key === 'X' || e.key === 'ч' || e.key === 'Ч' || e.key === 'Delete') { e.preventDefault(); toggleRej(CUR_FN, true, true); }
  else if (e.key === '[' || e.key === 'х' || e.key === 'Х') { e.preventDefault(); setTrimPoint('in'); }
  else if (e.key === ']' || e.key === 'ъ' || e.key === 'Ъ') { e.preventDefault(); setTrimPoint('out'); }
});

(async () => {
  await refreshState();
  if (STATE.scenes.length) selectClip(STATE.scenes[0].filename);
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
            ctype = mimetypes.guess_type(filepath)[0] or "application/octet-stream"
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
                            chunk = f.read(min(256 * 1024, rem))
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
                    chunk = f.read(256 * 1024)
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
                fn = os.path.basename(urllib.parse.unquote(path[len("/video/"):]))
                self.send_file_range(os.path.join(app.scenes_dir, fn))
                return
            if path.startswith("/export/"):
                fn = os.path.basename(urllib.parse.unquote(path[len("/export/"):]))
                self.send_file_range(os.path.join(app.exports_dir, fn))
                return
            if path.startswith("/api/source_frame/"):
                try:
                    idx = int(path.split("/")[-1])
                except ValueError:
                    self.send_error(400)
                    return
                sc = app.get_scene_by_idx(idx)
                if not sc or not os.path.exists(app.source_vid):
                    self.send_error(404)
                    return
                mid_t = 0.5 * (float(sc["t_start"]) + float(sc["t_end"]))
                cmd = [
                    "ffmpeg", "-hide_banner", "-loglevel", "error",
                    "-ss", f"{mid_t:.3f}", "-i", app.source_vid,
                    "-frames:v", "1", "-vf", "scale=1280:720", "-f", "image2pipe", "-vcodec", "mjpeg", "-q:v", "4", "-",
                ]
                res = subprocess.run(cmd, capture_output=True)
                if res.returncode != 0 or not res.stdout:
                    self.send_error(500)
                    return
                self.send_response(200)
                self.send_header("Content-Type", "image/jpeg")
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
            if path == "/api/toggle":
                ok, msg = app.toggle_select(os.path.basename(body.get("filename", "")), body.get("state"))
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/toggle_final":
                ok, msg = app.toggle_final(os.path.basename(body.get("filename", "")), body.get("include"))
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/reject":
                ok, msg = app.toggle_reject(os.path.basename(body.get("filename", "")), body.get("state"))
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/reorder":
                app.set_order([os.path.basename(x) for x in body.get("order", [])])
                self.send_json({"ok": True})
                return
            if path == "/api/trim":
                app.set_trim(os.path.basename(body.get("filename", "")), body.get("in"), body.get("out"))
                self.send_json({"ok": True})
                return
            if path == "/api/recrop":
                ok, msg = app.recrop_clip(int(body.get("idx", 0)), body.get("box", [0.32, 0.05, 0.73, 0.94]),
                                          body.get("t_start"), body.get("t_end"))
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/export":
                ok, msg = app.start_export(body)
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            self.send_error(404)

    return Handler


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=DEFAULT_SCENES_DIR)
    ap.add_argument("--source", default=DEFAULT_SOURCE_VID)
    ap.add_argument("--port", type=int, default=8765)
    args = ap.parse_args()

    app = AppState(args.dir, args.source)
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(app))
    print(f"OStimGTA Scene Selector GUI running at http://127.0.0.1:{args.port}", flush=True)
    print(f"Scenes dir: {app.scenes_dir} ({len(app.scenes)} clips)", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    srv.server_close()


if __name__ == "__main__":
    main()
