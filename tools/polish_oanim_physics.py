#!/usr/bin/env python3
"""
Rigid Shared-Scene Grounding & XY Anchoring for .oanim v2 Clips (1P & 2P).

Preserves 100% of every actor's original joint rotations AND 100% of the true 3D relative
placement (dx, dy, dz) between partners!
  - Applies ONE SHARED smooth vertical floor shift `tz(t)` to ALL actors equally so the
    lowest body contour across the scene sits flush at Z = +0.025m (zero mid-air floating,
    zero independent Z ripping of a partner off the other's lap/bed).
  - Applies ONE SHARED smooth horizontal XY anchor `(tx(t), ty(t))` to ALL actors equally
    so the pair stays centered at (0, 0) instead of swimming across the scene, while
    preserving all fast rhythmic movement and exact relative partner offset!
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np
from scipy.ndimage import gaussian_filter1d

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import audit_animations as aa  # noqa: E402
from retarget_somax_to_oanim import write_oanim_v2  # noqa: E402


def load_oanim_full52(path: Path) -> dict:
    with open(path, "rb") as f:
        raw_hdr = f.read(48)
        hdr = struct.unpack("<4sIIffIHHf4I", raw_hdr)
        magic, ver, flags, dur, fps, nFrames, nBones, _, skyH = hdr[:9]
        assert magic == b"OANM" and ver == 2, f"Unsupported oanim: {magic} v{ver}"
        slots = struct.unpack(f"<{nBones}I", f.read(nBones * 4))
        rpos = np.zeros((nFrames, 3), dtype=np.float64)
        rrot = np.zeros((nFrames, 4), dtype=np.float64)
        sp0 = np.zeros((nFrames, 3), dtype=np.float64)
        qd = np.zeros((nFrames, 52, 4), dtype=np.float64)
        qd[:, :, 3] = 1.0
        stride = 40 + nBones * 8
        buf = f.read(nFrames * stride)
        inv = 1.0 / 32767.0
        for fi in range(nFrames):
            off = fi * stride
            rpos[fi] = struct.unpack_from("<3f", buf, off)
            rrot[fi] = struct.unpack_from("<4f", buf, off + 12)
            sp0[fi] = struct.unpack_from("<3f", buf, off + 28)
            q_off = off + 40
            for bi, s in enumerate(slots):
                if s < 52:
                    qx, qy, qz, qw = struct.unpack_from("<4h", buf, q_off + bi * 8)
                    qd[fi, s] = aa.qnorm(np.array([qx * inv, qy * inv, qz * inv, qw * inv], dtype=np.float64))
    return {
        "rpos": rpos,
        "rrot": rrot,
        "spine0_off": sp0,
        "qdelta": qd,
        "fps": float(fps),
        "duration": float(dur),
        "loop": bool(flags & 2),
        "nFrames": nFrames,
    }


def fk_skyrim22(rpos_f: np.ndarray, sp0_f: np.ndarray, qd_f: np.ndarray) -> np.ndarray:
    pos = np.zeros((22, 3), dtype=np.float64)
    pos[0] = rpos_f
    for s in range(1, 22):
        p = int(aa.K_SKY_PARENT[s])
        pos[s] = (pos[0] + sp0_f) if s == 1 else (pos[p] + aa.qrot(qd_f[p], aa.K_SKY_REST_OFF[s]))
    return pos


def rigid_shared_ground_and_anchor(
    clips: list[dict],
    floor_sigma: float = 8.0,
    anchor_sigma: float = 18.0,
) -> dict:
    """
    Apply ONE IDENTICAL rigid translation (tx(t), ty(t), tz(t)) to ALL actors in the scene:
      - Preserves 100.0% of relative (dx, dy, dz) between Actor 0 and Actor 1 on every frame!
      - Grounds the pair's smooth lowest body contact flush onto Z = +0.025m (zero floating).
      - Anchors the pair's slow XY midpoint wander to (0, 0) (zero swimming across scene).
    """
    K = len(clips)
    N = min(c["nFrames"] for c in clips)

    # 1. Shared lowest Z across ALL actors on each frame
    shared_min_z = np.full(N, 1e9, dtype=np.float64)
    for c in clips:
        for t in range(N):
            j = fk_skyrim22(c["rpos"][t], c["spine0_off"][t], c["qdelta"][t])
            mz = float(j[:, 2].min())
            if mz < shared_min_z[t]:
                shared_min_z[t] = mz
    z_shift = gaussian_filter1d(shared_min_z, sigma=floor_sigma, mode="nearest") - 0.025
    for c in clips:
        c["rpos"][:N, 2] -= z_shift

    # 2. Shared XY midpoint drift removal (identical shift on all actors -> 0 relative distortion!)
    mid_xy = np.mean([c["rpos"][:N, :2] for c in clips], axis=0)  # (N, 2)
    xy_drift = gaussian_filter1d(mid_xy, sigma=anchor_sigma, axis=0, mode="nearest")
    for c in clips:
        c["rpos"][:N, :2] -= xy_drift

    # Diagnostics
    rep = {}
    for i, c in enumerate(clips):
        mz = np.array([fk_skyrim22(c["rpos"][t], c["spine0_off"][t], c["qdelta"][t])[:, 2].min() for t in range(0, N, 5)])
        sp = c["rpos"][:N].max(axis=0) - c["rpos"][:N].min(axis=0)
        rep[f"A{i}_span_xyz_m"] = [round(float(x), 2) for x in sp]
        rep[f"A{i}_minZ_p05_p50_p95_cm"] = [round(100.0 * float(np.percentile(mz, q)), 1) for q in (5, 50, 95)]
    if K == 2:
        rel = clips[1]["rpos"][:N] - clips[0]["rpos"][:N]
        rd = np.linalg.norm(rel, axis=1)
        rep["rel_3d_dist_p05_p50_p95_m"] = [round(float(np.percentile(rd, q)), 2) for q in (5, 50, 95)]
        rep["rel_dz_F_minus_M_p10_p50_p90_cm"] = [round(100.0 * float(np.percentile(rel[:, 2], q)), 1) for q in (10, 50, 90)]
    return rep


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("oanims", type=Path, nargs="+", help="1 (1P) or 2 (2P) .oanim v2 files")
    ap.add_argument("--floor-sigma", type=float, default=8.0)
    ap.add_argument("--anchor-sigma", type=float, default=18.0)
    args = ap.parse_args()
    assert len(args.oanims) in (1, 2)

    clips = [load_oanim_full52(p) for p in args.oanims]
    rep = rigid_shared_ground_and_anchor(clips, floor_sigma=args.floor_sigma, anchor_sigma=args.anchor_sigma)
    print(f"  [Rigid Shared Ground+Anchor]: {json.dumps(rep)}", flush=True)
    for p, c in zip(args.oanims, clips):
        write_oanim_v2(p, c)


if __name__ == "__main__":
    main()
