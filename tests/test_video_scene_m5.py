#!/usr/bin/env python3
"""M5 Regression & Acceptance Tests for Safe Installer, Rollback & Review UI.

Covers TZ Sections 14, 15 and acceptance.csv scenarios:
  1. F05 — Installing a video pack alongside existing packs preserves all
           existing manifest keys & files without duplicates, and cleanly
           uninstalls only the video pack.
  2. F06 — Mid-install failure restores target directory byte-for-byte
           (manifest.json, contact_tracks.bin, and zero leftover files).
  3. Conflict guard — Refuses to overwrite another pack's clip/scene unless `--force`.
  4. Review UI HTTP server — Serves `/`, `/api/project`, `/api/shot/<id>`,
           `/api/frame/<id>/<f>`, and persists `/api/edit` to `edits.jsonl`.
"""

from __future__ import annotations

import hashlib
import json
import shutil
import sys
import tempfile
import threading
import urllib.request
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import oanim_writer as ow  # noqa: E402
from video_scene.installer import install_video_pack, uninstall_video_pack  # noqa: E402
from video_scene.project import VideoSceneProject, load_json, save_json  # noqa: E402
from video_scene.review_ui import create_review_server  # noqa: E402


def _make_dummy_clip(path: Path, n_frames: int = 31) -> dict:
    rp = np.zeros((n_frames, 3), dtype=np.float64)
    rp[:, 2] = 0.96
    rr = np.zeros((n_frames, 4), dtype=np.float64)
    rr[:, 3] = 1.0
    s0 = np.zeros((n_frames, 3), dtype=np.float64)
    s0[:, 2] = 0.05
    qd = np.zeros((n_frames, 52, 4), dtype=np.float64)
    qd[:, :, 3] = 1.0
    return ow.write_oanim_v2(
        str(path),
        root_pos=rp,
        root_rot_delta=rr,
        spine0_off=s0,
        q_deltas=qd,
        slot_ids=list(range(52)),
        duration=(n_frames - 1) / 30.0,
        fps=30.0,
        is_looping=True,
    )


def _snapshot_tree(root: Path) -> dict[str, str]:
    snap = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            snap[p.relative_to(root).as_posix()] = hashlib.sha256(p.read_bytes()).hexdigest()
    return snap


def _build_two_packs(tmp: Path) -> tuple[Path, Path]:
    """Create a target dir with an existing pack + a new video staging dir."""
    target = tmp / "target_ostimgta"
    (target / "animations").mkdir(parents=True)
    (target / "data" / "scenes" / "basepack").mkdir(parents=True)
    # Copy actions so bake_contacts works
    shutil.copytree(REPO_ROOT / "dist" / "OStimGTA" / "data" / "actions", target / "data" / "actions")

    base_meta = _make_dummy_clip(target / "animations" / "base01_0.oanim")
    save_json(target / "animations" / "manifest.json", {
        "version": 2, "fps": 30, "animations": {"base01_0": base_meta}
    })
    save_json(target / "data" / "scenes" / "basepack" / "base01.json", {
        "name": "Base 01", "modpack": "BasePack", "length": 1.0,
        "defaultSpeed": 0, "tags": ["1p"], "furniture": "",
        "speeds": [{"animation": "base01", "playbackSpeed": 1.0, "displaySpeed": 1.0}],
        "actors": [{"animationIndex": 0, "scale": 1.0}],
        "actions": [], "navigations": [],
    })
    (target / "data" / "contact_tracks.bin").write_bytes(b"ORIGINAL_OCTK_BYTES_12345")

    staging = tmp / "staging_vidpack"
    (staging / "animations").mkdir(parents=True)
    (staging / "data" / "scenes" / "videopack").mkdir(parents=True)
    vid_meta = _make_dummy_clip(staging / "animations" / "vid_s001_0.oanim")
    save_json(staging / "animations" / "manifest.json", {
        "version": 2, "fps": 30, "animations": {"vid_s001_0": vid_meta}
    })
    save_json(staging / "data" / "scenes" / "videopack" / "vid_s001.json", {
        "name": "Vid S001", "modpack": "VideoPack", "length": 1.0,
        "defaultSpeed": 0, "tags": ["1p", "videoscene"], "furniture": "",
        "speeds": [{"animation": "vid_s001", "playbackSpeed": 1.0, "displaySpeed": 1.0}],
        "actors": [{"animationIndex": 0, "scale": 1.0}],
        "actions": [], "navigations": [],
    })
    return target, staging


def test_f05_f06_install_rollback_conflict_uninstall() -> None:
    with tempfile.TemporaryDirectory(prefix="ostimgta_m5_") as td:
        tmp = Path(td)
        target, staging = _build_two_packs(tmp)

        # 1. F06: Simulate mid-install crash and verify BYTE-EXACT rollback
        snap_before = _snapshot_tree(target)
        def _boom() -> None:
            raise RuntimeError("Simulated power loss mid-install")

        failed = False
        try:
            install_video_pack(
                staging, target, pack_id="vidpack_a", rebake_octk=True, _inject_failure_after_copy=_boom
            )
        except RuntimeError:
            failed = True
        assert failed, "Expected injected failure to raise"
        snap_after_rollback = _snapshot_tree(target)
        assert snap_after_rollback == snap_before, (
            f"F06 rollback mismatch! before={snap_before.keys()} after={snap_after_rollback.keys()}"
        )
        print("[PASS] F06 mid-install failure restored target directory byte-for-byte")

        # 2. F05: Clean install alongside existing pack preserves basepack keys
        res = install_video_pack(staging, target, pack_id="vidpack_a", rebake_octk=True)
        assert res["status"] == "installed"
        manifest = load_json(target / "animations" / "manifest.json")
        assert "base01_0" in manifest["animations"] and "vid_s001_0" in manifest["animations"]
        assert (target / "data" / "video_packs.json").is_file()
        assert (target / "data" / "contact_tracks.bin").read_bytes()[:4] == b"OCTK"
        print("[PASS] F05 install alongside existing pack preserved all keys + baked OCTK")

        # 3. Conflict check: another pack_id trying to overwrite same files must fail without --force
        conflict_caught = False
        try:
            install_video_pack(staging, target, pack_id="vidpack_other", rebake_octk=False)
        except FileExistsError:
            conflict_caught = True
        assert conflict_caught, "Expected conflict error for colliding pack files"
        print("[PASS] Cross-pack conflict detection prevented overwrite")

        # 4. Uninstall vidpack_a cleanly -> base01_0 untouched, vid_s001_0 removed
        ures = uninstall_video_pack(target, "vidpack_a", rebake_octk=True)
        assert ures["status"] == "uninstalled" and ures["removed_files"] == 2
        manifest2 = load_json(target / "animations" / "manifest.json")
        assert "base01_0" in manifest2["animations"] and "vid_s001_0" not in manifest2["animations"]
        assert not (target / "animations" / "vid_s001_0.oanim").exists()
        print("[PASS] Single-pack uninstall removed only video pack and preserved base pack")


def test_review_ui_http_api() -> None:
    proj_dir = REPO_ROOT / "local" / "video_scene_work" / "w0ladJ5g_m2"
    if not (proj_dir / "project.json").is_file():
        print("[SKIP] Review UI test: local/video_scene_work/w0ladJ5g_m2 not present")
        return

    # Copy project metadata into a temp dir so edits.jsonl test doesn't mutate real project
    with tempfile.TemporaryDirectory(prefix="ostimgta_ui_") as td:
        tmp_proj = Path(td) / "proj"
        shutil.copytree(proj_dir, tmp_proj)
        srv = create_review_server(tmp_proj, host="127.0.0.1", port=0)
        port = srv.server_address[1]
        th = threading.Thread(target=srv.serve_forever, daemon=True)
        th.start()
        try:
            base = f"http://127.0.0.1:{port}"
            html = urllib.request.urlopen(f"{base}/").read().decode("utf-8")
            assert "OStimGTA Video-Scene Studio" in html

            proj_resp = json.loads(urllib.request.urlopen(f"{base}/api/project").read())
            assert len(proj_resp["shots"]) >= 1
            sid = proj_resp["shots"][0]["shot_id"]

            shot_resp = json.loads(urllib.request.urlopen(f"{base}/api/shot/{sid}").read())
            assert len(shot_resp["active_actors"]) >= 1
            aid = shot_resp["active_actors"][0]["actor_id"]

            frame_resp = json.loads(urllib.request.urlopen(f"{base}/api/frame/{sid}/0").read())
            assert len(frame_resp["joints"]) == len(shot_resp["active_actors"])
            assert len(frame_resp["joints"][0]) == 26

            # Test POST /api/edit -> persists to edits.jsonl and updates tracks
            req = urllib.request.Request(
                f"{base}/api/edit",
                data=json.dumps({"op": "set_intended_sex", "shot_id": sid, "actor_id": aid, "value": "female"}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            edit_resp = json.loads(urllib.request.urlopen(req).read())
            assert edit_resp["ok"] is True

            shot_resp2 = json.loads(urllib.request.urlopen(f"{base}/api/shot/{sid}").read())
            assert shot_resp2["active_actors"][0]["intendedSex"] == "female"
            assert (tmp_proj / "edits.jsonl").is_file()
            print(f"[PASS] Review UI HTTP API (/, /api/project, /api/shot/{sid}, /api/frame/{sid}/0, /api/edit)")
        finally:
            srv.shutdown()
            srv.server_close()


def main() -> int:
    test_f05_f06_install_rollback_conflict_uninstall()
    test_review_ui_http_api()
    print("\nALL M5 TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
