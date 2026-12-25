#!/usr/bin/env python3
"""Staging package verifier (`video-scene verify <staging> --report qa.json`).

Validates:
  - Every `.oanim` file in `animations/` via `verify_oanim_file`
  - `animations/manifest.json` consistency with binary headers
  - 100% scene->animation link coverage via `convert_ostim.verify_scene_animation_coverage`
  - `data/contact_tracks.bin` (OCTK v1) header, size, and FNV1a-32 checksum
  - Optional native C++20 reader check (`OAnimClip`, `GraphTable`, `contact_tracks.h`)
"""

from __future__ import annotations

import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, List

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import bake_contacts as bc
import convert_ostim as cv
from .project import load_json, save_json


def verify_staging_package(
    staging_dir: str | Path,
    *,
    report_path: str | Path | None = None,
    run_cpp: bool = False,
) -> Dict[str, Any]:
    root = Path(staging_dir).resolve()
    anim_dir = root / "animations"
    data_dir = root / "data"
    manifest_path = anim_dir / "manifest.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"Missing manifest.json at {manifest_path}")

    manifest = load_json(manifest_path)
    clips_meta: Dict[str, Dict[str, Any]] = manifest.get("animations") or {}

    verified_clips = 0
    errors: List[str] = []

    for stem, meta in clips_meta.items():
        p = anim_dir / f"{stem}.oanim"
        if not p.is_file():
            errors.append(f"Missing .oanim file for manifest entry: {stem}")
            continue
        try:
            nf, nb, na, dur = cv.verify_oanim_file(str(p))
            if nf != int(meta.get("numFrames", -1)):
                errors.append(f"{stem}: numFrames mismatch ({nf} vs {meta.get('numFrames')})")
            if nb != int(meta.get("numBones", -1)):
                errors.append(f"{stem}: numBones mismatch ({nb} vs {meta.get('numBones')})")
            if abs(dur - float(meta.get("duration", -1.0))) > 1e-3:
                errors.append(f"{stem}: duration mismatch ({dur} vs {meta.get('duration')})")
            verified_clips += 1
        except Exception as e:
            errors.append(f"{stem}: {e}")

    refs, missing = cv.verify_scene_animation_coverage(str(data_dir), clips_meta)
    for m in missing:
        errors.append(f"Unresolved scene animation reference: {m}")

    octk_info: Dict[str, Any] = {"present": False}
    octk_path = data_dir / "contact_tracks.bin"
    if octk_path.is_file():
        raw = octk_path.read_bytes()
        if len(raw) < 32:
            errors.append("OCTK file truncated (<32 bytes)")
        else:
            magic, ver, ns, na, nc, names_sz, checksum, reserved = struct.unpack_from("<4s7I", raw)
            expected_len = 32 + 16 * ns + 12 * na + 16 * nc + names_sz
            actual_crc = bc.fnv1a32(raw[32:])
            if (magic, ver, reserved) != (b"OCTK", 1, 0):
                errors.append(f"Bad OCTK header: magic={magic!r}, ver={ver}, reserved={reserved}")
            if len(raw) != expected_len:
                errors.append(f"Bad OCTK size: {len(raw)} vs {expected_len}")
            if actual_crc != checksum:
                errors.append(f"Bad OCTK checksum: 0x{actual_crc:08x} vs 0x{checksum:08x}")
            octk_info = {
                "present": True,
                "version": ver,
                "speeds": ns,
                "actor_records": na,
                "contacts": nc,
                "bytes": len(raw),
                "checksum_ok": (actual_crc == checksum),
            }

    cpp_result: Dict[str, Any] = {"ran": False}
    if run_cpp and not errors:
        cpp_result = _run_cpp_verify(root)
        if not cpp_result.get("ok"):
            errors.append(f"C++ verification failed: {cpp_result.get('error')}")

    report = {
        "staging_dir": str(root),
        "ok": len(errors) == 0,
        "verified_clips": verified_clips,
        "manifest_clips": len(clips_meta),
        "verified_scene_refs": refs,
        "missing_refs": len(missing),
        "octk": octk_info,
        "cpp": cpp_result,
        "errors": errors,
    }
    if report_path is not None:
        save_json(Path(report_path), report)
    return report


def _run_cpp_verify(staging_root: Path) -> Dict[str, Any]:
    vcvars = Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat")
    if not vcvars.is_file():
        return {"ran": False, "ok": False, "error": "MSVC vcvars64.bat not found"}

    src = REPO_ROOT / "src"
    with tempfile.TemporaryDirectory(prefix="ostim_verify_cpp_") as d:
        tmp = Path(d)
        head = (src / "oanim.h").read_text(encoding="utf-8")
        head = head.split("class OAnimCache", 1)[0].replace("#include <windows.h>", "")
        (tmp / "clip_only.h").write_text(head + "\n} // namespace ostim\n", encoding="utf-8")

        cpp_file = tmp / "verify_pkg.cpp"
        cpp_file.write_text(r'''
#include <cassert>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include "clip_only.h"
#include "ostim_graph.h"
#include "contact_tracks.h"

int main() {
    using namespace ostim;
    GraphTable graph;
    if (!graph.load(".")) {
        std::cerr << "GraphTable::load failed\n";
        return 1;
    }
    const std::string octkPath = "data/contact_tracks.bin";
    std::ifstream octkTest(octkPath, std::ios::binary);
    bool hasOctk = octkTest.good();
    octkTest.close();
    if (hasOctk && !contacts::load(octkPath)) {
        std::cerr << "contacts::load failed\n";
        return 2;
    }

    int nodesChecked = 0, clipsChecked = 0;
    for (const auto *nodePtr : graph.getNodesFor(0)) {
        const auto &node = *nodePtr;
        if (!node.hasAnimation) continue;
        ++nodesChecked;
        for (int s = 0; s < (int)node.speeds.size(); ++s) {
            const auto *track = hasOctk ? contacts::find(node.id, s) : nullptr;
            for (int i = 0; i < node.actorCount(); ++i) {
                const auto stem = graph.animFileFor(node, s, i);
                const auto clip = OAnimClip::loadFromFile("animations/" + stem + ".oanim");
                if (!clip || clip->header.version != 2) {
                    std::cerr << "Failed to load clip: " << stem << "\n";
                    return 3;
                }
                if (track && i < track->actorCount) {
                    if (std::fabs(track->actors[i].durationSec - clip->duration()) >= 0.02f) {
                        std::cerr << "OCTK duration mismatch >= 20ms for " << stem << "\n";
                        return 4;
                    }
                }
                ++clipsChecked;
            }
        }
    }
    std::cout << "C++20 verify OK: " << nodesChecked << " nodes, " << clipsChecked << " clips\n";
    return 0;
}
''', encoding="utf-8")

        exe = tmp / "verify_pkg.exe"
        bat = tmp / "run.bat"
        bat.write_text(
            f'@echo off\r\n'
            f'call "{vcvars}" >nul\r\n'
            f'cl /nologo /std:c++20 /EHsc /utf-8 /I"{src}" /I"{tmp}" "{cpp_file}" /Fe:"{exe}"\r\n'
            f'if errorlevel 1 exit /b 10\r\n'
            f'"{exe}"\r\n',
            encoding="utf-8",
        )
        res = subprocess.run(["cmd.exe", "/c", str(bat)], cwd=staging_root, capture_output=True, text=True)
        return {
            "ran": True,
            "ok": res.returncode == 0,
            "stdout": res.stdout.strip(),
            "error": res.stderr.strip() if res.returncode != 0 else "",
        }
