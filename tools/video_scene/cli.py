#!/usr/bin/env python3
"""Command-line interface for `tools/video_scene` (TZ Section 15).

Commands:
  video-scene analyze   <input.mp4> --project <dir> [--profile local16]
  video-scene review    <project_dir> [--port 8765] [--no-browser]
  video-scene build     <project_dir> --out <staging_dir> [--mode draft|strict]
  video-scene verify    <staging_dir> [--report qa.json] [--cpp]
  video-scene install   <staging_dir> --target <ostimgta_dir> --pack-id <id>
  video-scene uninstall --target <ostimgta_dir> --pack-id <id>
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from .compiler import build_staging_package
from .installer import install_video_pack, uninstall_video_pack
from .project import VideoSceneProject
from .verify import verify_staging_package


def _cmd_analyze(args: argparse.Namespace) -> int:
    from .pipeline import analyze_video

    res = analyze_video(
        video_path=args.input,
        project_dir=args.project,
        profile=args.profile,
        start_s=args.start,
        end_s=args.end,
        detect_cuts=not args.no_cuts,
        conf_thresh=args.conf_thresh,
        max_shots=args.max_shots,
        frame_stride=args.frame_stride,
        lowres=args.lowres,
        checkpoint=args.checkpoint,
        resume=not args.no_resume,
        max_segment_s=args.max_segment_s,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


def _cmd_build(args: argparse.Namespace) -> int:
    project = VideoSceneProject(args.project)
    res = build_staging_package(
        project,
        out_dir=args.out,
        mode=args.mode,
        modpack=args.modpack,
        pack_prefix=args.prefix,
        segment_mode=args.segment_mode,
        bake_octk=not args.no_octk,
        workers=args.workers,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


def _cmd_verify(args: argparse.Namespace) -> int:
    res = verify_staging_package(
        args.staging,
        report_path=args.report,
        run_cpp=args.cpp,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0 if res.get("ok") else 1


def _cmd_review(args: argparse.Namespace) -> int:
    from .review_ui import serve_review_ui

    serve_review_ui(
        args.project,
        host=args.host,
        port=args.port,
        open_browser=not args.no_browser,
    )
    return 0


def _cmd_install(args: argparse.Namespace) -> int:
    res = install_video_pack(
        args.staging,
        args.target,
        pack_id=args.pack_id,
        rebake_octk=not args.no_octk,
        workers=args.workers,
        force=args.force,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


def _cmd_uninstall(args: argparse.Namespace) -> int:
    res = uninstall_video_pack(
        args.target,
        args.pack_id,
        rebake_octk=not args.no_octk,
        workers=args.workers,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="video-scene",
        description="Local monocular video-to-OStimGTA scene converter (main v2 / OCTK v1).",
    )
    sub = p.add_subparsers(dest="command", required=True)

    pa = sub.add_parser("analyze", help="Decode video, detect shots, track actors, recover 3D poses.")
    pa.add_argument("input", type=Path, help="Input video file (MP4/MOV/MKV/WebM).")
    pa.add_argument("--project", type=Path, required=True, help="Working project directory.")
    pa.add_argument("--profile", default="local16", choices=["local16", "fast", "cpu"], help="Resource profile.")
    pa.add_argument("--start", type=float, default=0.0, help="Start time in seconds.")
    pa.add_argument("--end", type=float, default=None, help="End time in seconds.")
    pa.add_argument("--no-cuts", action="store_true", help="Disable automatic shot cut detection.")
    pa.add_argument("--conf-thresh", type=float, default=0.40, help="Person detection confidence threshold.")
    pa.add_argument("--max-shots", type=int, default=None, help="Limit number of shots processed (for quick tests).")
    pa.add_argument("--frame-stride", type=int, default=1, help="Run 3D model every N 30Hz frames and SLERP in-between.")
    pa.add_argument("--lowres", action="store_true", help="Use low-res Anny body model for lower VRAM / higher speed.")
    pa.add_argument("--checkpoint", type=Path, default=None, help="Path to multihmr2.pt checkpoint.")
    pa.add_argument("--no-resume", action="store_true", help="Re-run all shots instead of resuming cached shots.")
    pa.add_argument("--max-segment-s", type=float, default=60.0, help="Maximum segment length in seconds.")
    pa.set_defaults(func=_cmd_analyze)

    pb = sub.add_parser("build", help="Compile project into OStimGTA .oanim v2 + scenes + OCTK v1 staging dir.")
    pb.add_argument("project", type=Path, help="Working project directory.")
    pb.add_argument("--out", type=Path, required=True, help="Output staging directory.")
    pb.add_argument("--mode", default="draft", choices=["draft", "strict"], help="Export validation mode.")
    pb.add_argument("--segment-mode", default="segments", choices=["segments", "shot", "loops"], help="Node slicing strategy.")
    pb.add_argument("--modpack", default="VideoScene", help="Modpack name for scene JSONs.")
    pb.add_argument("--prefix", default=None, help="Optional animation/scene ID prefix.")
    pb.add_argument("--no-octk", action="store_true", help="Skip baking contact_tracks.bin.")
    pb.add_argument("--workers", type=int, default=1, help="Worker count for bake_contacts.")
    pb.set_defaults(func=_cmd_build)

    pv = sub.add_parser("verify", help="Verify staging package clips, manifest, scene refs, and OCTK v1.")
    pv.add_argument("staging", type=Path, help="Staging directory to verify.")
    pv.add_argument("--report", type=Path, default=None, help="Optional path to save JSON report.")
    pv.add_argument("--cpp", action="store_true", help="Also verify with native C++20 main loaders.")
    pv.set_defaults(func=_cmd_verify)

    pr = sub.add_parser("review", help="Launch offline local Video-Scene Studio UI.")
    pr.add_argument("project", type=Path, nargs="?", default=None, help="Optional project directory to open.")
    pr.add_argument("--host", default="127.0.0.1", help="Bind host.")
    pr.add_argument("--port", type=int, default=8765, help="Bind port.")
    pr.add_argument("--no-browser", action="store_true", help="Do not auto-open browser.")
    pr.set_defaults(func=_cmd_review)

    pi = sub.add_parser("install", help="Atomically install a staging pack into OStimGTA with rollback.")
    pi.add_argument("staging", type=Path, help="Staging directory to install.")
    pi.add_argument("--target", type=Path, required=True, help="Target OStimGTA installation directory.")
    pi.add_argument("--pack-id", required=True, help="Unique video pack identifier.")
    pi.add_argument("--no-octk", action="store_true", help="Skip re-baking contact_tracks.bin.")
    pi.add_argument("--workers", type=int, default=1, help="Worker count for bake_contacts.")
    pi.add_argument("--force", action="store_true", help="Overwrite conflicting files from other packs.")
    pi.set_defaults(func=_cmd_install)

    pu = sub.add_parser("uninstall", help="Uninstall a single video pack cleanly.")
    pu.add_argument("--target", type=Path, required=True, help="Target OStimGTA installation directory.")
    pu.add_argument("--pack-id", required=True, help="Video pack identifier to remove.")
    pu.add_argument("--no-octk", action="store_true", help="Skip re-baking contact_tracks.bin.")
    pu.add_argument("--workers", type=int, default=1, help="Worker count for bake_contacts.")
    pu.set_defaults(func=_cmd_uninstall)

    return p


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
