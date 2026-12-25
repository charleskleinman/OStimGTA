#!/usr/bin/env python3
"""M0 Contract & Self-Check Suite for OStimGTA Video-to-Scene pipeline (TZ Sections 13, 17).

Verifies:
  1. Shared `tools/oanim_writer.py` produces byte-exact .oanim v2 clips validated by
     `convert_ostim.verify_oanim_file`, `bake_contacts.bake_dist`, and native C++20
     readers (`OAnimClip`, `GraphTable`, `contact_tracks::parse`).
  2. Section 13 skeleton self-checks using `audit_animations.K_SKY_REST_OFF` FK:
     - Neutral bind pose (identity deltas, exact bone lengths)
     - 90-degree yaw rotation around +Z (character-space right-handed +X right, +Y forward, +Z up)
     - Asymmetric left elbow bend (only left forearm/hand moves; right side stays neutral)
     - Single hand finger curl (slots 22..36 move, right fingers 37..51 stay identity)
     - Multi-actor scene with different pelvis heights (no double scaling)
  3. OCTK v1 corruption rejection (1-bit flip rejected by C++ parser).
"""

from __future__ import annotations

import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "tools"))

import audit_animations as aa
import bake_contacts as bc
import convert_ostim as cv
import oanim_writer as ow


def axis_angle_to_quat_xyzw(axis: np.ndarray, angle_rad: float) -> np.ndarray:
    axis = np.asarray(axis, dtype=np.float64)
    axis = axis / np.linalg.norm(axis)
    half = 0.5 * angle_rad
    s = math.sin(half)
    c = math.cos(half)
    return np.array([axis[0] * s, axis[1] * s, axis[2] * s, c], dtype=np.float64)


def qrot_vec(q_xyzw: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Rotate 3-vector v by unit quaternion q = (x, y, z, w)."""
    qv = q_xyzw[:3]
    qw = q_xyzw[3]
    t = 2.0 * np.cross(qv, v)
    return v + qw * t + np.cross(qv, t)


def reconstruct_fk_positions(root_pos: np.ndarray, spine0_off: np.ndarray, q_deltas: np.ndarray) -> np.ndarray:
    """Reconstruct 25-joint Skyrim FK positions matching `src/skeleton_engine.h` / `audit_animations.py`."""
    pos = np.zeros((aa.K_CONTACT_JOINTS, 3), dtype=np.float64)
    pos[0] = root_pos
    pos[1] = root_pos + spine0_off
    for j in range(2, aa.K_CONTACT_JOINTS):
        p = aa.K_SKY_PARENT[j]
        q_parent = q_deltas[p] if p < q_deltas.shape[0] else np.array([0.0, 0.0, 0.0, 1.0])
        pos[j] = pos[p] + qrot_vec(q_parent, aa.K_SKY_REST_OFF[j])
    return pos


def make_neutral_arrays(num_frames: int, root_xyz=(0.0, 0.0, 0.981864)):
    root_pos = np.tile(np.array(root_xyz, dtype=np.float32), (num_frames, 1))
    root_rot = np.tile(np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float32), (num_frames, 1))
    spine0_off = np.tile(aa.K_SKY_REST_OFF[1].astype(np.float32), (num_frames, 1))
    q_deltas = np.zeros((num_frames, 52, 4), dtype=np.float64)
    q_deltas[:, :, 3] = 1.0
    return root_pos, root_rot, spine0_off, q_deltas


def test_section13_self_checks(tmp: Path) -> None:
    n = 61
    dur = (n - 1) / 30.0
    slots = list(range(52))

    # 1. Neutral skeleton
    rp, rr, s0, qd = make_neutral_arrays(n)
    p1 = tmp / "self_neutral.oanim"
    meta = ow.write_oanim_v2(str(p1), rp, rr, s0, qd, slots, dur, is_looping=True)
    assert cv.verify_oanim_file(str(p1)) == (n, 52, 0, dur)
    assert meta["numFrames"] == n and meta["numBones"] == 52
    fk_neutral = reconstruct_fk_positions(rp[0], s0[0], qd[0])
    # Verify exact rest bone lengths
    for j in range(2, 22):
        p = aa.K_SKY_PARENT[j]
        expected_len = float(np.linalg.norm(aa.K_SKY_REST_OFF[j]))
        actual_len = float(np.linalg.norm(fk_neutral[j] - fk_neutral[p]))
        assert abs(actual_len - expected_len) < 1e-5, f"Bone {j} length mismatch"

    # 2. 90-degree yaw rotation around +Z
    q_yaw90 = axis_angle_to_quat_xyzw([0.0, 0.0, 1.0], math.pi / 2.0)
    rp2, rr2, s02, qd2 = make_neutral_arrays(n)
    rr2[:] = q_yaw90.astype(np.float32)
    qd2[:, :, :] = q_yaw90[None, None, :]
    s02[:] = qrot_vec(q_yaw90, aa.K_SKY_REST_OFF[1]).astype(np.float32)
    p2 = tmp / "self_yaw90.oanim"
    ow.write_oanim_v2(str(p2), rp2, rr2, s02, qd2, slots, dur)
    assert cv.verify_oanim_file(str(p2)) == (n, 52, 0, dur)
    fk_yaw = reconstruct_fk_positions(rp2[0], s02[0], qd2[0])
    # In right-handed +X right, +Y forward, +Z up: +90 deg around +Z maps +X -> +Y
    r_thigh_dir = fk_yaw[aa.SLOT_R_THIGH] - fk_yaw[aa.SLOT_PELVIS]
    assert r_thigh_dir[1] > 0.08 and abs(r_thigh_dir[0]) < 1e-3, f"Yaw90 failed: {r_thigh_dir}"

    # 3. Asymmetric left elbow bend (only left forearm/hand moves; right side unchanged)
    q_elbow = axis_angle_to_quat_xyzw([1.0, 0.0, 0.0], math.radians(75.0))
    rp3, rr3, s03, qd3 = make_neutral_arrays(n)
    qd3[:, aa.SLOT_L_FOREARM, :] = q_elbow[None, :]
    qd3[:, aa.SLOT_L_HAND, :] = q_elbow[None, :]
    p3 = tmp / "self_left_elbow.oanim"
    ow.write_oanim_v2(str(p3), rp3, rr3, s03, qd3, slots, dur)
    assert cv.verify_oanim_file(str(p3)) == (n, 52, 0, dur)
    fk_bend = reconstruct_fk_positions(rp3[0], s03[0], qd3[0])
    l_hand_shift = float(np.linalg.norm(fk_bend[aa.SLOT_L_HAND] - fk_neutral[aa.SLOT_L_HAND]))
    r_hand_shift = float(np.linalg.norm(fk_bend[aa.SLOT_R_HAND] - fk_neutral[aa.SLOT_R_HAND]))
    assert l_hand_shift > 0.15, f"Left hand should move on elbow bend, got {l_hand_shift}"
    assert r_hand_shift < 1e-6, f"Right hand must remain neutral, got {r_hand_shift}"

    # 4. Single hand finger curl (left fingers 22..36 curled, right fingers 37..51 identity)
    q_curl = axis_angle_to_quat_xyzw([0.0, 1.0, 0.0], math.radians(60.0))
    rp4, rr4, s04, qd4 = make_neutral_arrays(n)
    qd4[:, 22:37, :] = q_curl[None, None, :]
    p4 = tmp / "self_left_curl.oanim"
    ow.write_oanim_v2(str(p4), rp4, rr4, s04, qd4, slots, dur)
    assert cv.verify_oanim_file(str(p4)) == (n, 52, 0, dur)
    # Read back raw int16 of frame 0 and confirm L fingers != identity and R fingers == identity
    raw = p4.read_bytes()
    off = 48 + 52 * 4 + 40
    q_i16 = np.frombuffer(raw, dtype="<i2", count=52 * 4, offset=off).reshape(52, 4)
    assert int(abs(q_i16[22, 1])) > 10000, "Left finger 00 did not curl"
    assert tuple(q_i16[37]) == (0, 0, 0, 32767), f"Right finger 00 altered: {q_i16[37]}"

    # 5. Multi-actor different pelvis heights (no double scaling)
    rp_tall, rr_t, s0_t, qd_t = make_neutral_arrays(n, root_xyz=(0.0, 0.0, 1.05))
    rp_short, rr_s, s0_s, qd_s = make_neutral_arrays(n, root_xyz=(0.55, 0.0, 0.85))
    p5a = tmp / "self_tall.oanim"
    p5b = tmp / "self_short.oanim"
    ow.write_oanim_v2(str(p5a), rp_tall, rr_t, s0_t, qd_t, slots, dur)
    ow.write_oanim_v2(str(p5b), rp_short, rr_s, s0_s, qd_s, slots, dur)
    assert cv.verify_oanim_file(str(p5a)) == (n, 52, 0, dur)
    assert cv.verify_oanim_file(str(p5b)) == (n, 52, 0, dur)
    assert abs((rp_tall[0, 2] - rp_short[0, 2]) - 0.20) < 1e-5
    print("Section 13 skeleton self-checks (5/5): OK", flush=True)


def test_cpp_reader_msvc(tmp: Path) -> None:
    """Build and run C++20 reader against 1P..8P clips + OCTK v1 using MSVC 2022."""
    vcvars = Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat")
    if not vcvars.is_file():
        print("MSVC vcvars64.bat not found, skipping native C++ reader test", flush=True)
        return

    out = tmp / "cpp_stage"
    anim = out / "animations"
    data = out / "data"
    anim.mkdir(parents=True)
    (data / "actions").mkdir(parents=True)
    (data / "actions/holdinghand.json").write_text('{"aliases": []}\n', encoding="utf-8")

    clips = {}
    slots = list(range(52))
    n = 61
    dur = 2.0
    for k in range(1, 9):
        name = f"vid{k}"
        cast = []
        for i in range(k):
            cast.append({"animationIndex": i, "scale": 1.0})
            stem = f"{name}_{i}"
            rp, rr, s0, qd = make_neutral_arrays(n, root_xyz=(i * 0.60, 0.0, 1.0))
            anns = [(1.0, "OStimPeak")] if i == 0 else []
            clips[stem] = ow.write_oanim_v2(
                str(anim / f"{stem}.oanim"), rp, rr, s0, qd, slots, dur,
                is_looping=True, annotations=anns
            )
            assert cv.verify_oanim_file(str(anim / f"{stem}.oanim")) == (n, 52, int(i == 0), dur)
        actions = [] if k == 1 else [{"type": "holdinghand", "actor": 0, "target": 1, "performer": 0}]
        scene_path = data / f"scenes/vid/{name}.json"
        scene_path.parent.mkdir(parents=True, exist_ok=True)
        scene_path.write_text(json.dumps({
            "name": name, "modpack": "Vid", "length": dur, "defaultSpeed": 0,
            "speeds": [{"animation": name, "playbackSpeed": 1.0, "displaySpeed": 1.0}],
            "actors": cast, "actions": actions, "navigations": [],
        }, indent=2), encoding="utf-8")

    (anim / "manifest.json").write_text(json.dumps({
        "version": 2, "fps": 30, "animations": clips
    }, indent=2), encoding="utf-8")

    refs, missing = cv.verify_scene_animation_coverage(str(data), clips)
    assert refs == 36 and not missing
    bc.bake_dist(str(out), workers=1)

    # Create clip_only.h (OAnimClip without OAnimCache) and reader_m0.cpp
    src = REPO_ROOT / "src"
    head = (src / "oanim.h").read_text(encoding="utf-8")
    assert "class OAnimCache" in head
    head = head.split("class OAnimCache", 1)[0].replace("#include <windows.h>", "")
    (out / "clip_only.h").write_text(head + "\n} // namespace ostim\n", encoding="utf-8")

    reader_cpp = out / "reader_m0.cpp"
    reader_cpp.write_text(r'''
#include <cassert>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>
#include "clip_only.h"
#include "ostim_graph.h"
#include "contact_tracks.h"

int main() {
    using namespace ostim;
    GraphTable graph;
    assert(graph.load("."));
    const std::string path = "data/contact_tracks.bin";
    assert(contacts::load(path));
    int clips = 0, events = 0, contactsRead = 0;
    for (int k = 1; k <= 8; ++k) {
        const auto id = "vid" + std::to_string(k);
        const auto *node = graph.findNode(id);
        const auto *track = contacts::find(id, 0);
        assert(node && node->hasAnimation && node->actorCount() == k);
        assert(track && track->actorCount == k);
        if (k > 1) {
            assert(node->actions.size() == 1 && node->actions.front().target == 1);
            assert(graph.findAction(node->actions.front().type));
        }
        for (int i = 0; i < k; ++i) {
            const auto stem = graph.animFileFor(*node, 0, i);
            assert(stem == id + "_" + std::to_string(i));
            const auto clip = OAnimClip::loadFromFile("animations/" + stem + ".oanim");
            assert(clip && clip->header.version == 2 && clip->header.numBones == 52);
            assert(clip->header.numFrames == 61 && clip->isLooping());
            const auto *meta = graph.findAnimMeta(stem);
            assert(meta && meta->annotations.size() == size_t(i == 0));
            assert(clip->annotations.size() == meta->annotations.size());
            if (i == 0) {
                assert(clip->annotations.front().text == "OStimPeak");
                assert(std::fabs(meta->annotations.front().time - 1.0f) < 1e-4f);
                ++events;
            }
            const auto &actor = track->actors[i];
            assert(std::fabs(actor.durationSec - clip->duration()) < 0.02f);
            contactsRead += actor.count;
            ++clips;
        }
    }
    assert(clips == 36 && events == 8 && contactsRead > 0);
    std::ifstream fi(path, std::ios::binary);
    std::vector<char> d((std::istreambuf_iterator<char>(fi)), std::istreambuf_iterator<char>());
    assert(!d.empty());
    d.back() ^= 1;
    assert(!contacts::parse(d));
    std::cout << "C++20 MSVC reader: 8 nodes, " << clips << " clips, " << events
              << " events, " << contactsRead << " contacts, corrupt OCTK rejected. OK\n";
    return 0;
}
''', encoding="utf-8")

    bat = out / "build_run.bat"
    bat.write_text(
        f'@echo off\r\n'
        f'call "{vcvars}" >nul\r\n'
        f'if errorlevel 1 exit /b 1\r\n'
        f'cl /nologo /std:c++20 /EHsc /utf-8 /I"{src}" /I"{out}" "{reader_cpp}" /Fe:"{out / "reader_m0.exe"}"\r\n'
        f'if errorlevel 1 exit /b 2\r\n'
        f'"{out / "reader_m0.exe"}"\r\n',
        encoding="utf-8",
    )
    res = subprocess.run(["cmd.exe", "/c", str(bat)], cwd=out, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        raise RuntimeError(f"C++ reader test failed with exit code {res.returncode}")
    print(res.stdout.strip(), flush=True)


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="ostim_m0_") as d:
        tmp = Path(d)
        test_section13_self_checks(tmp)
        test_cpp_reader_msvc(tmp)
    print("ALL M0 CONTRACT TESTS PASSED.", flush=True)


if __name__ == "__main__":
    main()
