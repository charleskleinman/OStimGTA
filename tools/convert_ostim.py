#!/usr/bin/env python3
"""
OStimNG + Multi-Pack -> OStimGTA Complete Asset Conversion Pipeline.

Converts ALL 10 humanoid OStim Standalone animation packs (base OStimNG + 9 addon packs
under _ref/packs/) into dist/OStimGTA:
  1. All Havok .hkx animations -> binary .oanim v1 clips + manifest.json
     + verified canonical Skyrim bind pose diagnostic report.
     Supports all observed Skyrim/XPMSSE/Billyy/Anub track layouts (97, 99, 108, 109,
     115, 120, 126, 156, 242) via dynamic bone-name FK resolution.
  2. Tetherball Adapted vs Spawned FOMOD deduplication:
     Selects Adapted variants (verified to match base OStimNG furniture Z-anchors & carry
     real bed/chair/bench/table/wall/shelf furniture tags, avoiding +0.60m mid-air floating
     from Spawned AnimObject furniture clips) while always keeping *InvisibleFurniture /
     AnubsFurniture / NCK30Furniture.
  3. OSex port integration: matches osex_<mod>_<suffix> to 0Sx...-<suffix>.hkx
     case-insensitively, applies assorted_patches/OSA Vanilla & OSA Attire overlays,
     and injects timed annotations from annotations-vanilla.json & annotations-attire.json.
  4. OARE integration with assorted_patches/OARE scene, HKX & annotation overlays.
  5. Scene JSON normalization: normalizes "modpack" to clean 10-pack labels, deduplicates
     and merges Tetherball manualHubs/tt_*.json navigations across modules/packs,
     materializes reverse "origin" navigation edges so C++ GraphTable connects all packs,
     and excludes unplayable scenes / missing speed clips cleanly.
  6. Merges all supporting OStim JSONs (actions, action tags, facial expressions,
     furniture types, sequences, voice sets, options, actor properties, equip objects,
     events), UTF-8 translations, WAV sounds, and RGBA PNG icons (<=128x128, using
     hub-icons/ostim theme for Tetherball packs).
"""

from __future__ import annotations

import argparse
import glob
import hashlib
import json
import math
import multiprocessing
import os
import re
import shutil
import struct
import sys
import threading
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor, as_completed
from dataclasses import dataclass
from typing import Callable, Dict, Iterable, List, Optional, Sequence, Set, Tuple

import numpy as np
from PIL import Image

# Ensure sibling import of verified Havok decoder
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

try:
    import inspect_hkx as ih  # noqa: E402
except ImportError:
    from tools import inspect_hkx as ih  # type: ignore  # noqa: E402


class ConversionCancelled(Exception):
    """Raised when conversion is cancelled via cancel_event."""
    pass


# ---------------------------------------------------------------------------
# Constants & Canonical Humanoid Bone Slot Enum (MUST match C++ loader!)
# ---------------------------------------------------------------------------

OANIM_MAGIC = b"OANM"
OANIM_VERSION = 1
OANIM_FLAG_HAS_ROOT_POS = 1 << 0
OANIM_FLAG_LOOPING = 1 << 1
OANIM_TARGET_FPS = 30.0
SKYRIM_TO_METERS = 1.0 / 70.0  # 1 Skyrim unit = 1/70 m (~1.42857 cm)

DEFAULT_REF_DATA = r"z:\PycharmProjects\GTA-mods\mod_OStim_GTA\_ref\OStimNG\data"
DEFAULT_PACKS_DIR = r"z:\PycharmProjects\GTA-mods\mod_OStim_GTA\_ref\packs"
DEFAULT_OUT_DIR = r"z:\PycharmProjects\GTA-mods\mod_OStim_GTA\dist\OStimGTA"

# Canonical 56-slot humanoid enum:
# (slot_id, canonical_slot_name, default_skyrim_track_index, accepted_skyrim_bone_names)
CANONICAL_SLOTS: List[Tuple[int, str, int, Tuple[str, ...]]] = [
    (0, "PELVIS", 5, ("NPC Pelvis [Pelv]",)),
    (1, "SPINE0", 24, ("NPC Spine [Spn0]",)),
    (2, "SPINE1", 25, ("NPC Spine1 [Spn1]",)),
    (3, "SPINE2", 26, ("NPC Spine2 [Spn2]",)),
    (4, "NECK", 35, ("NPC Neck [Neck]",)),
    (5, "HEAD", 36, ("NPC Head [Head]",)),
    (6, "L_CLAVICLE", 27, ("NPC L Clavicle [LClv]", "NPC Clavicle [Clv].L")),
    (7, "L_UPPERARM", 28, ("NPC L UpperArm [LUar]", "NPC UpperArm [Uar].L")),
    (8, "L_FOREARM", 29, ("NPC L Forearm [LLar]", "NPC Forearm [Lar].L")),
    (9, "L_HAND", 38, ("NPC L Hand [LHnd]", "NPC Hand [Hnd].L")),
    (10, "R_CLAVICLE", 30, ("NPC R Clavicle [RClv]", "NPC Clavicle [Clv].R")),
    (11, "R_UPPERARM", 31, ("NPC R UpperArm [RUar]", "NPC UpperArm [Uar].R")),
    (12, "R_FOREARM", 32, ("NPC R Forearm [RLar]", "NPC Forearm [Lar].R")),
    (13, "R_HAND", 39, ("NPC R Hand [RHnd]", "NPC Hand [Hnd].R")),
    (14, "L_THIGH", 6, ("NPC L Thigh [LThg]", "NPC Thigh [Thg].L")),
    (15, "L_CALF", 7, ("NPC L Calf [LClf]", "NPC Calf [Clf].L")),
    (16, "L_FOOT", 8, ("NPC L Foot [Lft ]", "NPC Foot [ft ].L")),
    (17, "L_TOE0", 50, ("NPC L Toe0 [LToe]", "NPC Toe0 [Toe].L")),
    (18, "R_THIGH", 9, ("NPC R Thigh [RThg]", "NPC Thigh [Thg].R")),
    (19, "R_CALF", 10, ("NPC R Calf [RClf]", "NPC Calf [Clf].R")),
    (20, "R_FOOT", 11, ("NPC R Foot [Rft ]", "NPC Foot [ft ].R")),
    (21, "R_TOE0", 51, ("NPC R Toe0 [RToe]", "NPC Toe0 [Toe].R")),
    # 22..36: Left fingers (Thumb 00..02, Index 10..12, Middle 20..22, Ring 30..32, Pinky 40..42)
    (22, "L_FINGER00", 67, ("NPC L Finger00 [LF00]", "NPC Finger00 [F00].L")),
    (23, "L_FINGER01", 68, ("NPC L Finger01 [LF01]", "NPC Finger01 [F01].L")),
    (24, "L_FINGER02", 69, ("NPC L Finger02 [LF02]", "NPC Finger02 [F02].L")),
    (25, "L_FINGER10", 70, ("NPC L Finger10 [LF10]", "NPC Finger10 [F10].L")),
    (26, "L_FINGER11", 71, ("NPC L Finger11 [LF11]", "NPC Finger11 [F11].L")),
    (27, "L_FINGER12", 72, ("NPC L Finger12 [LF12]", "NPC Finger12 [F12].L")),
    (28, "L_FINGER20", 73, ("NPC L Finger20 [LF20]", "NPC Finger20 [F20].L")),
    (29, "L_FINGER21", 74, ("NPC L Finger21 [LF21]", "NPC Finger21 [F21].L")),
    (30, "L_FINGER22", 75, ("NPC L Finger22 [LF22]", "NPC Finger22 [F22].L")),
    (31, "L_FINGER30", 76, ("NPC L Finger30 [LF30]", "NPC Finger30 [F30].L")),
    (32, "L_FINGER31", 77, ("NPC L Finger31 [LF31]", "NPC Finger31 [F31].L")),
    (33, "L_FINGER32", 78, ("NPC L Finger32 [LF32]", "NPC Finger32 [F32].L")),
    (34, "L_FINGER40", 79, ("NPC L Finger40 [LF40]", "NPC Finger40 [F40].L")),
    (35, "L_FINGER41", 80, ("NPC L Finger41 [LF41]", "NPC Finger41 [F41].L")),
    (36, "L_FINGER42", 81, ("NPC L Finger42 [LF42]", "NPC Finger42 [F42].L")),
    # 37..51: Right fingers (Thumb 00..02, Index 10..12, Middle 20..22, Ring 30..32, Pinky 40..42)
    (37, "R_FINGER00", 82, ("NPC R Finger00 [RF00]", "NPC Finger00 [F00].R")),
    (38, "R_FINGER01", 83, ("NPC R Finger01 [RF01]", "NPC Finger01 [F01].R")),
    (39, "R_FINGER02", 84, ("NPC R Finger02 [RF02]", "NPC Finger02 [F02].R")),
    (40, "R_FINGER10", 85, ("NPC R Finger10 [RF10]", "NPC Finger10 [F10].R")),
    (41, "R_FINGER11", 86, ("NPC R Finger11 [RF11]", "NPC Finger11 [F11].R")),
    (42, "R_FINGER12", 87, ("NPC R Finger12 [RF12]", "NPC Finger12 [F12].R")),
    (43, "R_FINGER20", 88, ("NPC R Finger20 [RF20]", "NPC Finger20 [F20].R")),
    (44, "R_FINGER21", 89, ("NPC R Finger21 [RF21]", "NPC Finger21 [F21].R")),
    (45, "R_FINGER22", 90, ("NPC R Finger22 [RF22]", "NPC Finger22 [F22].R")),
    (46, "R_FINGER30", 91, ("NPC R Finger30 [RF30]", "NPC Finger30 [F30].R")),
    (47, "R_FINGER31", 92, ("NPC R Finger31 [RF31]", "NPC Finger31 [F31].R")),
    (48, "R_FINGER32", 93, ("NPC R Finger32 [RF32]", "NPC Finger32 [F32].R")),
    (49, "R_FINGER40", 94, ("NPC R Finger40 [RF40]", "NPC Finger40 [F40].R")),
    (50, "R_FINGER41", 95, ("NPC R Finger41 [RF41]", "NPC Finger41 [F41].R")),
    (51, "R_FINGER42", 96, ("NPC R Finger42 [RF42]", "NPC Finger42 [F42].R")),
    # 52..55: XPMSSE extras (tracks 100/102/105/106 in 242-track, or 127/129/132/133 in 156-track)
    (52, "L_BREAST", 100, ("NPC L Breast",)),
    (53, "R_BREAST", 102, ("NPC R Breast",)),
    (54, "L_BUTT", 105, ("NPC L Butt",)),
    (55, "R_BUTT", 106, ("NPC R Butt",)),
]

SLOT_NAMES = {sid: name for sid, name, _, _ in CANONICAL_SLOTS}
SLOT_DEFAULT_TRACK = {sid: tidx for sid, _, tidx, _ in CANONICAL_SLOTS}

# Structural (non-slot) FK helper bones needed to evaluate world transforms accurately
# across ALL track layouts (97, 99, 108, 109, 115, 120, 126, 156, 242).
FK_STRUCTURAL_BONES: Dict[str, Tuple[int, Tuple[str, ...]]] = {
    "ROOT": (0, ("NPC Root [Root]",)),
    "COM": (4, ("NPC COM [COM ]",)),
    "L_PREBREAST": (99, ("NPC L PreBreast",)),
    "R_PREBREAST": (101, ("NPC R PreBreast",)),
    "L_PREBUTT": (103, ("NPC L PreButt",)),
    "R_PREBUTT": (104, ("NPC R PreButt",)),
}

# Logical parent hierarchy by canonical bone key (resolved to per-clip track indices at runtime).
# Critically verified on OStim2PMissionaryMF_S1_1.hkx: SPINE0 is child of COM, NOT PELVIS!
LOGICAL_PARENTS: Dict[str, Optional[str]] = {
    "ROOT": None,
    "COM": "ROOT",
    "PELVIS": "COM",
    # Legs (children of PELVIS)
    "L_THIGH": "PELVIS", "L_CALF": "L_THIGH", "L_FOOT": "L_CALF", "L_TOE0": "L_FOOT",
    "R_THIGH": "PELVIS", "R_CALF": "R_THIGH", "R_FOOT": "R_CALF", "R_TOE0": "R_FOOT",
    # Spine -> Neck -> Head (SPINE0 is child of COM!)
    "SPINE0": "COM", "SPINE1": "SPINE0", "SPINE2": "SPINE1",
    "NECK": "SPINE2", "HEAD": "NECK",
    # Arms (children of SPINE2)
    "L_CLAVICLE": "SPINE2", "L_UPPERARM": "L_CLAVICLE", "L_FOREARM": "L_UPPERARM", "L_HAND": "L_FOREARM",
    "R_CLAVICLE": "SPINE2", "R_UPPERARM": "R_CLAVICLE", "R_FOREARM": "R_UPPERARM", "R_HAND": "R_FOREARM",
    # Left fingers (children of L_HAND)
    "L_FINGER00": "L_HAND", "L_FINGER01": "L_FINGER00", "L_FINGER02": "L_FINGER01",
    "L_FINGER10": "L_HAND", "L_FINGER11": "L_FINGER10", "L_FINGER12": "L_FINGER11",
    "L_FINGER20": "L_HAND", "L_FINGER21": "L_FINGER20", "L_FINGER22": "L_FINGER21",
    "L_FINGER30": "L_HAND", "L_FINGER31": "L_FINGER30", "L_FINGER32": "L_FINGER31",
    "L_FINGER40": "L_HAND", "L_FINGER41": "L_FINGER40", "L_FINGER42": "L_FINGER41",
    # Right fingers (children of R_HAND)
    "R_FINGER00": "R_HAND", "R_FINGER01": "R_FINGER00", "R_FINGER02": "R_FINGER01",
    "R_FINGER10": "R_HAND", "R_FINGER11": "R_FINGER10", "R_FINGER12": "R_FINGER11",
    "R_FINGER20": "R_HAND", "R_FINGER21": "R_FINGER20", "R_FINGER22": "R_FINGER21",
    "R_FINGER30": "R_HAND", "R_FINGER31": "R_FINGER30", "R_FINGER32": "R_FINGER31",
    "R_FINGER40": "R_HAND", "R_FINGER41": "R_FINGER40", "R_FINGER42": "R_FINGER41",
    # XPMSSE Breasts (children of SPINE2 via PreBreast) and Butt (children of PELVIS via PreButt)
    "L_PREBREAST": "SPINE2", "L_BREAST": "L_PREBREAST",
    "R_PREBREAST": "SPINE2", "R_BREAST": "R_PREBREAST",
    "L_PREBUTT": "PELVIS", "L_BUTT": "L_PREBUTT",
    "R_PREBUTT": "PELVIS", "R_BUTT": "R_PREBUTT",
}

# Verified canonical track-index parent map (used for base OStim bind pose & diagnostics)
SKYRIM_PARENTS: Dict[int, Optional[int]] = {
    0: None, 4: 0, 5: 4,
    6: 5, 7: 6, 8: 7, 50: 8,
    9: 5, 10: 9, 11: 10, 51: 11,
    24: 4, 25: 24, 26: 25, 35: 26, 36: 35,
    27: 26, 28: 27, 29: 28, 38: 29,
    30: 26, 31: 30, 32: 31, 39: 32,
    67: 38, 68: 67, 69: 68, 70: 38, 71: 70, 72: 71, 73: 38, 74: 73, 75: 74,
    76: 38, 77: 76, 78: 77, 79: 38, 80: 79, 81: 80,
    82: 39, 83: 82, 84: 83, 85: 39, 86: 85, 87: 86, 88: 39, 89: 88, 90: 89,
    91: 39, 92: 91, 93: 92, 94: 39, 95: 94, 96: 95,
    99: 26, 100: 99, 101: 26, 102: 101, 103: 5, 105: 103, 104: 5, 106: 104,
}


def _build_topo_order(parents: Dict[int, Optional[int]]) -> List[int]:
    order: List[int] = []
    visited: Set[int] = set()

    def visit(node: int) -> None:
        if node in visited:
            return
        par = parents[node]
        if par is not None:
            visit(par)
        visited.add(node)
        order.append(node)

    for k in sorted(parents.keys()):
        visit(k)
    return order


FK_TOPO_ORDER_ALL = _build_topo_order(SKYRIM_PARENTS)
FK_TOPO_ORDER_BASE = [b for b in FK_TOPO_ORDER_ALL if b < 97]

# Excluded Spawned FOMOD folders across Tetherball packs (Adapted variant selected instead)
EXCLUDED_SPAWNED_DIRS = (
    "anubsspawnfurniture",
    "billyysspawnedfurniture",
    "billyysdomspawnedfurniture",
    "leitospawnedfurniture",
    "nibblesspawnedfurniture",
    "nck30spawned",
)

PACK_ORDER = [
    "OStim",
    "Billyy",
    "Anub",
    "OARE",
    "Leito",
    "Nibbles",
    "Lovemaking",
    "NCK30",
    "Community",
    "OSex",
]


# ---------------------------------------------------------------------------
# Quaternion Math (xyzw convention, NumPy batched + scalar helpers)
# ---------------------------------------------------------------------------

def qmul_scalar(q1: Tuple[float, float, float, float], q2: Tuple[float, float, float, float]) -> Tuple[float, float, float, float]:
    x1, y1, z1, w1 = q1
    x2, y2, z2, w2 = q2
    return (
        w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2,
        w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2,
        w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2,
        w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2,
    )


def qinv_scalar(q: Tuple[float, float, float, float]) -> Tuple[float, float, float, float]:
    x, y, z, w = q
    n2 = x * x + y * y + z * z + w * w
    return (-x / n2, -y / n2, -z / n2, w / n2)


def qnorm_scalar(q: Tuple[float, float, float, float]) -> Tuple[float, float, float, float]:
    x, y, z, w = q
    n = math.sqrt(x * x + y * y + z * z + w * w)
    if n < 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    return (x / n, y / n, z / n, w / n)


def qmirror_x_scalar(q: Tuple[float, float, float, float]) -> Tuple[float, float, float, float]:
    """Mirror a rotation across the YZ plane (X -> -X): M * R * M has quaternion (qx, -qy, -qz, qw)."""
    return (q[0], -q[1], -q[2], q[3])


def qangle_deg(q: Tuple[float, float, float, float]) -> float:
    w = max(-1.0, min(1.0, abs(q[3])))
    return math.degrees(2.0 * math.acos(w))


def qmul_batch(q1: np.ndarray, q2: np.ndarray) -> np.ndarray:
    """Batch Hamilton product of (..., 4) xyzw quaternions."""
    x1, y1, z1, w1 = q1[..., 0], q1[..., 1], q1[..., 2], q1[..., 3]
    x2, y2, z2, w2 = q2[..., 0], q2[..., 1], q2[..., 2], q2[..., 3]
    out = np.empty(np.broadcast_shapes(q1.shape, q2.shape), dtype=np.float64)
    out[..., 0] = w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2
    out[..., 1] = w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2
    out[..., 2] = w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2
    out[..., 3] = w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2
    return out


def qnorm_batch(q: np.ndarray) -> np.ndarray:
    n = np.linalg.norm(q, axis=-1, keepdims=True)
    safe = np.where(n > 1e-12, n, 1.0)
    out = q / safe
    zero_mask = (n[..., 0] <= 1e-12)
    if np.any(zero_mask):
        out[zero_mask] = np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)
    return out


def qrot_batch(q: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Rotate batch of (N, 3) vectors v by (N, 4) unit xyzw quaternions q."""
    qxyz = q[..., :3]
    qw = q[..., 3:4]
    t = 2.0 * np.cross(qxyz, v)
    return v + qw * t + np.cross(qxyz, t)


def enforce_hemisphere_continuity(quats: np.ndarray) -> np.ndarray:
    """Ensure w >= 0 on frame 0 and dot(q[f], q[f-1]) >= 0 for all f >= 1."""
    out = quats.copy()
    if out.shape[0] == 0:
        return out
    if out[0, 3] < 0.0:
        out[0] = -out[0]
    if out.shape[0] > 1:
        dots = np.einsum("ij,ij->i", out[1:], out[:-1])
        flips = dots < 0.0
        if np.any(flips):
            sign_parity = np.cumsum(flips) & 1
            out[1:][sign_parity == 1] *= -1.0
    return out


# ---------------------------------------------------------------------------
# Vectorized Cox-de Boor B-Spline Evaluation
# ---------------------------------------------------------------------------

def eval_bspline_batch(
    u_arr: np.ndarray,
    degree: int,
    knots: Sequence[int],
    ctrl_pts: Sequence[Sequence[float]],
    normalize_quat: bool = False,
) -> np.ndarray:
    """Vectorized Cox-de Boor B-spline evaluation for an array of parameter values u_arr."""
    m = u_arr.shape[0]
    knots_np = np.asarray(knots, dtype=np.float64)
    ctrl_np = np.asarray(ctrl_pts, dtype=np.float64)
    num_ctrl = ctrl_np.shape[0]
    n = num_ctrl - 1

    spans = np.searchsorted(knots_np, u_arr, side="right") - 1
    spans = np.where(u_arr >= knots_np[n + 1], n, spans)
    spans = np.where(u_arr <= knots_np[degree], degree, spans)
    spans = np.clip(spans, degree, n)

    N = np.zeros((m, degree + 1), dtype=np.float64)
    left = np.zeros((m, degree + 1), dtype=np.float64)
    right = np.zeros((m, degree + 1), dtype=np.float64)
    N[:, 0] = 1.0

    for j in range(1, degree + 1):
        left[:, j] = u_arr - knots_np[spans + 1 - j]
        right[:, j] = knots_np[spans + j] - u_arr
        saved = np.zeros(m, dtype=np.float64)
        for r in range(j):
            denom = right[:, r + 1] + left[:, j - r]
            temp = np.where(denom != 0.0, N[:, r] / np.where(denom != 0.0, denom, 1.0), 0.0)
            N[:, r] = saved + right[:, r + 1] * temp
            saved = left[:, j - r] * temp
        N[:, j] = saved

    offsets = np.arange(degree + 1, dtype=np.int64)[None, :] - degree
    ctrl_idx = spans[:, None] + offsets
    gathered = ctrl_np[ctrl_idx]
    res = np.einsum("mi,mid->md", N, gathered)

    if normalize_quat:
        res = qnorm_batch(res)
    return res


def sample_tracks_batch(
    info: ih.HKXAnimationInfo,
    sample_times: np.ndarray,
    track_ids: Sequence[int],
) -> Tuple[Dict[int, np.ndarray], Dict[int, np.ndarray]]:
    """Sample local positions & rotations for required tracks at all sample_times."""
    num_frames = sample_times.shape[0]
    frames_per_block = max(1, info.max_frames_per_block - 1)
    if info.frame_duration > 0.0:
        global_frames = np.clip(
            sample_times / info.frame_duration,
            0.0,
            float(max(0, info.num_frames - 1)),
        )
    else:
        global_frames = np.zeros(num_frames, dtype=np.float64)

    block_indices = np.minimum((global_frames // frames_per_block).astype(np.int32), info.num_blocks - 1)
    local_frames = global_frames - block_indices * frames_per_block

    local_pos: Dict[int, np.ndarray] = {t: np.empty((num_frames, 3), dtype=np.float64) for t in track_ids}
    local_rot: Dict[int, np.ndarray] = {t: np.empty((num_frames, 4), dtype=np.float64) for t in track_ids}

    for b in range(info.num_blocks):
        frame_mask = (block_indices == b)
        if not np.any(frame_mask):
            continue
        tracks, consumed, expected = ih.decode_spline_block(info, b)
        if consumed != expected:
            raise RuntimeError(
                f"Block {b} byte mismatch in {info.path}: consumed={consumed} vs expected={expected}"
            )
        u_sub = local_frames[frame_mask]
        m = u_sub.shape[0]
        for tid in track_ids:
            tr = tracks[tid]
            if tr.pos_spline is not None:
                deg, knots, pts = tr.pos_spline
                local_pos[tid][frame_mask] = eval_bspline_batch(u_sub, deg, knots, pts, normalize_quat=False)
            else:
                local_pos[tid][frame_mask] = np.broadcast_to(
                    np.asarray(tr.pos_static, dtype=np.float64), (m, 3)
                )
            if tr.rot_spline is not None:
                deg, knots, pts = tr.rot_spline
                local_rot[tid][frame_mask] = eval_bspline_batch(u_sub, deg, knots, pts, normalize_quat=True)
            else:
                local_rot[tid][frame_mask] = np.broadcast_to(
                    np.asarray(qnorm_scalar(tr.rot_static), dtype=np.float64), (m, 4)
                )

    return local_pos, local_rot


def run_fk_batch(
    local_pos: Dict[int, np.ndarray],
    local_rot: Dict[int, np.ndarray],
    topo_order: Sequence[int],
    parents: Optional[Dict[int, Optional[int]]] = None,
) -> Tuple[Dict[int, np.ndarray], Dict[int, np.ndarray]]:
    """Run vectorized forward kinematics in topological order."""
    pmap = SKYRIM_PARENTS if parents is None else parents
    world_pos: Dict[int, np.ndarray] = {}
    world_rot: Dict[int, np.ndarray] = {}
    for b in topo_order:
        par = pmap[b]
        if par is None:
            world_pos[b] = local_pos[b]
            world_rot[b] = local_rot[b]
        else:
            world_pos[b] = world_pos[par] + qrot_batch(world_rot[par], local_pos[b])
            world_rot[b] = qnorm_batch(qmul_batch(world_rot[par], local_rot[b]))
    return world_pos, world_rot


# ---------------------------------------------------------------------------
# Canonical Skyrim Symmetric Reference Bind Pose Construction & Verification
# ---------------------------------------------------------------------------

@dataclass
class CanonicalBindPose:
    sky_pelvis_height_m: float
    bind_quat_by_slot: Dict[int, np.ndarray]
    bind_inv_quat_by_slot: Dict[int, np.ndarray]
    source_standing_file: str
    source_242_file: str


def build_canonical_bind_pose(anim_root: str) -> CanonicalBindPose:
    """
    Build the exact left-right symmetric canonical Skyrim neutral standing bind pose
    in canonical character basis (Right = +X, Forward = +Y, Up = +Z, ground Z = 0).
    """
    stand_m_matches = glob.glob(os.path.join(anim_root, "**", "OStim1PStandingM_0.hkx"), recursive=True)
    stand_242_matches = glob.glob(
        os.path.join(anim_root, "**", "OStim2PStandingApartToSittingMF_0.hkx"), recursive=True
    )
    if not stand_m_matches:
        raise FileNotFoundError("Could not find OStim1PStandingM_0.hkx for canonical bind pose")
    if not stand_242_matches:
        raise FileNotFoundError("Could not find OStim2PStandingApartToSittingMF_0.hkx for 242-track bind pose")

    stand_m_path = stand_m_matches[0]
    stand_242_path = stand_242_matches[0]

    info_m = ih.parse_hkx(stand_m_path)
    t0 = np.array([0.0], dtype=np.float64)
    lpos_m, lrot_m = sample_tracks_batch(info_m, t0, FK_TOPO_ORDER_BASE)
    wpos_m, wrot_m = run_fk_batch(lpos_m, lrot_m, FK_TOPO_ORDER_BASE)

    info_242 = ih.parse_hkx(stand_242_path)
    lpos_242, lrot_242 = sample_tracks_batch(info_242, t0, FK_TOPO_ORDER_ALL)

    sky_pelvis_height_m = float(wpos_m[5][0, 2] * SKYRIM_TO_METERS)

    bind_q: Dict[int, Tuple[float, float, float, float]] = {}
    bind_q[0] = (0.0, 0.0, 0.0, 1.0)
    for sid in (1, 2, 3, 4, 5):
        tid = SLOT_DEFAULT_TRACK[sid]
        bind_q[sid] = qnorm_scalar(tuple(float(v) for v in wrot_m[tid][0]))

    left_to_right = [
        (6, 10), (7, 11), (8, 12), (9, 13),
        (14, 18), (15, 19), (16, 20), (17, 21),
    ] + [(22 + i, 37 + i) for i in range(15)]

    for l_sid, r_sid in left_to_right:
        l_tid = SLOT_DEFAULT_TRACK[l_sid]
        ql = qnorm_scalar(tuple(float(v) for v in wrot_m[l_tid][0]))
        qr = qnorm_scalar(qmirror_x_scalar(ql))
        bind_q[l_sid] = ql
        bind_q[r_sid] = qr

    q_spine2 = bind_q[3]
    q_pelvis = bind_q[0]
    q_l_prebr = tuple(float(v) for v in lrot_242[99][0])
    q_l_br = tuple(float(v) for v in lrot_242[100][0])
    q_r_prebr = tuple(float(v) for v in lrot_242[101][0])
    q_r_br = tuple(float(v) for v in lrot_242[102][0])
    q_l_prebu = tuple(float(v) for v in lrot_242[103][0])
    q_l_bu = tuple(float(v) for v in lrot_242[105][0])
    q_r_prebu = tuple(float(v) for v in lrot_242[104][0])
    q_r_bu = tuple(float(v) for v in lrot_242[106][0])

    bind_q[52] = qnorm_scalar(qmul_scalar(qmul_scalar(q_spine2, q_l_prebr), q_l_br))
    bind_q[53] = qnorm_scalar(qmul_scalar(qmul_scalar(q_spine2, q_r_prebr), q_r_br))
    bind_q[54] = qnorm_scalar(qmul_scalar(qmul_scalar(q_pelvis, q_l_prebu), q_l_bu))
    bind_q[55] = qnorm_scalar(qmul_scalar(qmul_scalar(q_pelvis, q_r_prebu), q_r_bu))

    bind_quat_np = {sid: np.asarray(q, dtype=np.float64) for sid, q in bind_q.items()}
    bind_inv_np = {sid: np.asarray(qinv_scalar(q), dtype=np.float64) for sid, q in bind_q.items()}

    return CanonicalBindPose(
        sky_pelvis_height_m=sky_pelvis_height_m,
        bind_quat_by_slot=bind_quat_np,
        bind_inv_quat_by_slot=bind_inv_np,
        source_standing_file=stand_m_path,
        source_242_file=stand_242_path,
    )


def verify_vectorized_bspline(anim_root: str) -> None:
    """Assert vectorized B-spline evaluation matches scalar inspect_hkx to < 1e-11."""
    test_path = glob.glob(os.path.join(anim_root, "**", "OStim1PStandingF_0.hkx"), recursive=True)[0]
    info = ih.parse_hkx(test_path)
    tracks, _, _ = ih.decode_spline_block(info, 0)
    u_test = np.linspace(0.0, float(info.max_frames_per_block - 1), 37, dtype=np.float64)
    max_err_p = 0.0
    max_err_r = 0.0
    for tid in (4, 5, 6, 7, 8, 24, 25, 26, 28, 29, 36):
        tr = tracks[tid]
        if tr.pos_spline is not None:
            deg, knots, pts = tr.pos_spline
            vp = eval_bspline_batch(u_test, deg, knots, pts, normalize_quat=False)
            for i, u in enumerate(u_test):
                sp = ih.eval_bspline_vec3(float(u), deg, knots, pts)
                max_err_p = max(max_err_p, float(np.max(np.abs(vp[i] - np.asarray(sp)))))
        if tr.rot_spline is not None:
            deg, knots, pts = tr.rot_spline
            vr = eval_bspline_batch(u_test, deg, knots, pts, normalize_quat=True)
            for i, u in enumerate(u_test):
                sr = ih.eval_bspline_quat(float(u), deg, knots, pts)
                max_err_r = max(max_err_r, float(np.max(np.abs(vr[i] - np.asarray(sr)))))
    if max_err_p > 1e-11 or max_err_r > 1e-11:
        raise AssertionError(f"Vectorized B-spline mismatch! pos_err={max_err_p}, rot_err={max_err_r}")


def run_bind_pose_diagnostics(anim_root: str, bind: CanonicalBindPose, report_path: str) -> str:
    """Verify FK & canonical basis on standing idles and lying missionary scenes."""
    lines: List[str] = []
    lines.append("# Canonical Skyrim Bind Pose & FK Retargeting Verification Report")
    lines.append("")
    lines.append(f"- Canonical standing source: `{os.path.basename(bind.source_standing_file)}` (frame 0, L/R symmetrized)")
    lines.append(f"- Canonical 242-track source: `{os.path.basename(bind.source_242_file)}` (Breasts/Butt relative rest)")
    lines.append(f"- Scale factor: `SKYRIM_TO_METERS = 1/70 = {SKYRIM_TO_METERS:.8f} m/unit`")
    lines.append(f"- Canonical coordinate basis: **Right = +X, Forward = +Y, Up = +Z**, ground at **Z = 0**")
    lines.append(f"- Verified `skyPelvisHeight`: **{bind.sky_pelvis_height_m:.6f} m**")
    lines.append("")

    check_clips = [
        ("OStim1PStandingF_0.hkx", "standing"),
        ("OStim1PStandingM_0.hkx", "standing"),
        ("OStim2PMissionaryMF_S1_0.hkx", "kneeling_male"),
        ("OStim2PMissionaryMF_S1_1.hkx", "lying_female"),
    ]
    inspect_bones = [
        (0, 5, "Pelvis"), (5, 36, "Head"), (9, 38, "L_Hand"), (13, 39, "R_Hand"),
        (14, 6, "L_Thigh"), (18, 9, "R_Thigh"), (16, 8, "L_Foot"), (20, 11, "R_Foot"),
        (17, 50, "L_Toe0"), (21, 51, "R_Toe0"),
    ]

    for fname, mode in check_clips:
        p = glob.glob(os.path.join(anim_root, "**", fname), recursive=True)[0]
        info = ih.parse_hkx(p)
        topo = FK_TOPO_ORDER_ALL if info.num_transform_tracks >= 242 else FK_TOPO_ORDER_BASE
        t0 = np.array([0.0], dtype=np.float64)
        lpos, lrot = sample_tracks_batch(info, t0, topo)
        wpos, wrot = run_fk_batch(lpos, lrot, topo)

        lines.append(f"## `{fname}` (frame 0, tracks={info.num_transform_tracks}, dur={info.duration:.2f}s)")
        lines.append("")
        lines.append("| Slot | World Pos (m) `(X, Y, Z)` | `Q_delta` `(x, y, z, w)` | Delta Angle |")
        lines.append("|------|---------------------------|--------------------------|-------------|")

        pos_m = {}
        delta_q = {}
        for sid, tid, lbl in inspect_bones:
            pm = wpos[tid][0] * SKYRIM_TO_METERS
            pos_m[lbl] = pm
            qd = qmul_scalar(tuple(float(v) for v in wrot[tid][0]), tuple(float(v) for v in bind.bind_inv_quat_by_slot[sid]))
            if qd[3] < 0.0:
                qd = tuple(-x for x in qd)
            delta_q[lbl] = qd
            ang = qangle_deg(qd)
            lines.append(
                f"| `{lbl:<7s}` | `({pm[0]:+6.3f}, {pm[1]:+6.3f}, {pm[2]:+6.3f})` | "
                f"`({qd[0]:+.4f}, {qd[1]:+.4f}, {qd[2]:+.4f}, {qd[3]:+.4f})` | `{ang:6.2f}°` |"
            )

        pelv_head = pos_m["Head"] - pos_m["Pelvis"]
        lines.append("")

        if mode == "standing":
            assert 0.0 <= pos_m["L_Foot"][2] <= 0.14
            assert 0.0 <= pos_m["R_Foot"][2] <= 0.14
            assert -0.02 <= pos_m["L_Toe0"][2] <= 0.05
            assert 0.85 <= pos_m["Pelvis"][2] <= 1.05
            assert 1.50 <= pos_m["Head"][2] <= 1.75
            assert pos_m["L_Thigh"][0] < 0.0 and pos_m["R_Thigh"][0] > 0.0
            assert pos_m["L_Toe0"][1] > pos_m["L_Foot"][1]
            assert pos_m["R_Toe0"][1] > pos_m["R_Foot"][1]
            assert qangle_deg(delta_q["Pelvis"]) < 15.0
            assert qangle_deg(delta_q["Head"]) < 15.0
        elif mode == "lying_female":
            assert 0.08 <= pos_m["Pelvis"][2] <= 0.30
            assert pelv_head[1] > 0.55 and abs(pelv_head[2]) < 0.15
            pelv_fwd = qrot_batch(wrot[5], np.array([[0.0, 1.0, 0.0]]))[0]
            assert pelv_fwd[2] > 0.70

    report_text = "\n".join(lines)
    os.makedirs(os.path.dirname(report_path), exist_ok=True)
    with open(report_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(report_text)
    return report_text


# ---------------------------------------------------------------------------
# Generalized Dynamic Bone-Name & FK Resolution (All Track Counts)
# ---------------------------------------------------------------------------

def resolve_fk_and_slots(
    info: ih.HKXAnimationInfo,
) -> Tuple[List[Tuple[int, int]], Dict[int, Optional[int]], List[int], int]:
    """
    Resolve (slot_tracks, parents_by_track, topo_order, pelvis_track) dynamically for ANY
    Skyrim/XPMSSE/Billyy/Anub track layout (97, 99, 108, 109, 115, 120, 126, 156, 242).

    Crucial safety rule for slots 52..55 (L/R Breast & Butt):
      - When embedded annotation_track_names are present, ONLY include slots 52..55 and
        PreBreast/PreButt if their exact bone names exist in the file! (108/109/115/120/126-
        track Billyy/Anub clips store Wing/Item bones at tracks 99..106, while 156-track
        Billyy clips store PreBreast/Breast/PreButt/Butt at tracks 126..133!)
      - When annotation_track_names are absent, ONLY include XPMSSE slots 52..55 if
        num_transform_tracks == 242 (verified canonical XPMSSE layout).
    """
    n_tracks = info.num_transform_tracks
    name_to_idx: Dict[str, int] = {}
    if len(info.annotation_track_names) == n_tracks:
        for idx, nm in enumerate(info.annotation_track_names):
            if nm and nm not in name_to_idx:
                name_to_idx[nm] = idx
    has_names = bool(name_to_idx)

    key_to_track: Dict[str, int] = {}

    # 1. Resolve structural root/COM
    for key in ("ROOT", "COM"):
        def_idx, cands = FK_STRUCTURAL_BONES[key]
        tidx: Optional[int] = None
        if has_names:
            for c in cands:
                if c in name_to_idx:
                    tidx = name_to_idx[c]
                    break
        if tidx is None and def_idx < n_tracks:
            tidx = def_idx
        if tidx is not None:
            key_to_track[key] = tidx

    # 2. Resolve base 52 canonical slots (0..51)
    slot_tracks: List[Tuple[int, int]] = []
    for sid, sname, def_idx, cands in CANONICAL_SLOTS:
        if sid >= 52:
            continue
        tidx = None
        if has_names:
            for c in cands:
                if c in name_to_idx:
                    tidx = name_to_idx[c]
                    break
        if tidx is None and def_idx < n_tracks:
            tidx = def_idx
        if tidx is not None:
            key_to_track[sname] = tidx
            slot_tracks.append((sid, tidx))

    # 3. Resolve XPMSSE extra anatomy (slots 52..55 + PreBreast/PreButt helpers)
    xpmsse_pairs = [
        (52, "L_BREAST", "L_PREBREAST"),
        (53, "R_BREAST", "R_PREBREAST"),
        (54, "L_BUTT", "L_PREBUTT"),
        (55, "R_BUTT", "R_PREBUTT"),
    ]
    slot_meta_by_id = {sid: (sname, def_idx, cands) for sid, sname, def_idx, cands in CANONICAL_SLOTS}
    for sid, sname, pre_key in xpmsse_pairs:
        _, def_idx, cands = slot_meta_by_id[sid]
        pre_def, pre_cands = FK_STRUCTURAL_BONES[pre_key]

        t_bone: Optional[int] = None
        t_pre: Optional[int] = None
        if has_names:
            for c in cands:
                if c in name_to_idx:
                    t_bone = name_to_idx[c]
                    break
            for c in pre_cands:
                if c in name_to_idx:
                    t_pre = name_to_idx[c]
                    break
        elif n_tracks == 242:
            t_bone = def_idx
            t_pre = pre_def

        if t_bone is not None:
            if t_pre is not None:
                key_to_track[pre_key] = t_pre
            key_to_track[sname] = t_bone
            slot_tracks.append((sid, t_bone))

    # 4. Build per-clip parent map by resolved track index
    parents_by_track: Dict[int, Optional[int]] = {}
    for key, tidx in key_to_track.items():
        par_key = LOGICAL_PARENTS.get(key)
        # If PreBreast/PreButt is absent in some custom rig, attach Breast/Butt directly to Spine2/Pelvis
        while par_key is not None and par_key not in key_to_track:
            par_key = LOGICAL_PARENTS.get(par_key)
        parents_by_track[tidx] = key_to_track[par_key] if par_key is not None else None

    topo_order = _build_topo_order(parents_by_track)
    pelvis_track = key_to_track["PELVIS"]
    return slot_tracks, parents_by_track, topo_order, pelvis_track


# ---------------------------------------------------------------------------
# Single HKX -> .oanim Conversion
# ---------------------------------------------------------------------------

def convert_single_hkx(
    hkx_path: str,
    out_oanim_path: str,
    is_looping: bool,
    sky_pelvis_height_m: float,
    bind_inv_by_slot: Dict[int, np.ndarray],
    extra_annotations: Sequence[Tuple[float, str]] = (),
) -> Dict:
    """Convert one .hkx file to .oanim v1 binary format and return manifest metadata."""
    info = ih.parse_hkx(hkx_path)
    slot_tracks, parents_by_track, topo_order, pelvis_track = resolve_fk_and_slots(info)
    num_bones = len(slot_tracks)

    # Uniform target bake timestamps at 30 FPS preserving exact last frame at duration
    duration = float(info.duration)
    if duration <= 0.0 or info.num_frames <= 1:
        num_frames = 1
        sample_times = np.array([0.0], dtype=np.float64)
    else:
        num_intervals = max(1, int(round(duration * OANIM_TARGET_FPS)))
        num_frames = num_intervals + 1
        sample_times = np.linspace(0.0, duration, num_frames, dtype=np.float64)

    # Vectorized spline sampling + dynamic FK
    local_pos, local_rot = sample_tracks_batch(info, sample_times, topo_order)
    world_pos, world_rot = run_fk_batch(local_pos, local_rot, topo_order, parents_by_track)

    # Pelvis position in meters (Right=+X, Forward=+Y, Up=+Z, ground Z=0)
    root_pos = (world_pos[pelvis_track] * SKYRIM_TO_METERS).astype(np.float32)

    # Pelvis delta rotation (float32, hemisphere continuous)
    pelvis_delta = qnorm_batch(qmul_batch(world_rot[pelvis_track], bind_inv_by_slot[0][None, :]))
    pelvis_delta = enforce_hemisphere_continuity(pelvis_delta)
    root_rot_delta = pelvis_delta.astype(np.float32)

    # Quantized int16 bone deltas (F, num_bones, 4)
    q_deltas_i16 = np.empty((num_frames, num_bones, 4), dtype=np.int16)
    for bi, (sid, tid) in enumerate(slot_tracks):
        qd = qnorm_batch(qmul_batch(world_rot[tid], bind_inv_by_slot[sid][None, :]))
        qd = enforce_hemisphere_continuity(qd)
        q_deltas_i16[:, bi, :] = np.clip(np.rint(qd * 32767.0), -32767, 32767).astype(np.int16)

    if not (np.all(np.isfinite(root_pos)) and np.all(np.isfinite(root_rot_delta))):
        raise ValueError(f"Non-finite root transform in {hkx_path}")

    # Merge embedded HKX annotations + injected JSON annotations (deduplicated)
    seen_anns: Set[Tuple[int, str]] = set()
    anns: List[Tuple[float, bytes]] = []

    def add_ann(atime: float, atext: str) -> None:
        atext = atext.strip()
        if not atext:
            return
        dedup_key = (int(round(atime * 1000.0)), atext.lower())
        if dedup_key in seen_anns:
            return
        seen_anns.add(dedup_key)
        txt_bytes = atext.encode("utf-8")
        if len(txt_bytes) > 65535:
            txt_bytes = txt_bytes[:65535]
        anns.append((float(atime), txt_bytes))

    for _, _, atime, atext in info.annotations:
        if atext:
            add_ann(float(atime), atext)
    for atime, atext in extra_annotations:
        if atext:
            add_ann(float(atime), atext)

    anns.sort(key=lambda x: x[0])
    if len(anns) > 65535:
        anns = anns[:65535]
    num_annotations = len(anns)

    flags = OANIM_FLAG_HAS_ROOT_POS | (OANIM_FLAG_LOOPING if is_looping else 0)

    # 1. OAnimHeader (48 bytes)
    header = struct.pack(
        "<4sIIffIHHf4I",
        OANIM_MAGIC,
        OANIM_VERSION,
        flags,
        duration,
        OANIM_TARGET_FPS,
        num_frames,
        num_bones,
        num_annotations,
        float(sky_pelvis_height_m),
        0, 0, 0, 0,
    )
    assert len(header) == 48

    # 2. Bone Slot Table
    slot_table = struct.pack(f"<{num_bones}I", *(sid for sid, _ in slot_tracks))

    # 3. Tightly packed frame data
    frame_dtype = np.dtype(
        [
            ("rootPos", "<f4", (3,)),
            ("rootRotDelta", "<f4", (4,)),
            ("qDelta", "<i2", (num_bones, 4)),
        ]
    )
    frames_arr = np.empty(num_frames, dtype=frame_dtype)
    frames_arr["rootPos"] = root_pos
    frames_arr["rootRotDelta"] = root_rot_delta
    frames_arr["qDelta"] = q_deltas_i16
    frames_bytes = frames_arr.tobytes()

    expected_frame_bytes = num_frames * (12 + 16 + num_bones * 8)
    assert len(frames_bytes) == expected_frame_bytes

    # 4. Annotations
    ann_chunks = []
    for atime, txt_bytes in anns:
        ann_chunks.append(struct.pack("<fH", atime, len(txt_bytes)))
        ann_chunks.append(txt_bytes)
    ann_bytes = b"".join(ann_chunks)

    os.makedirs(os.path.dirname(out_oanim_path), exist_ok=True)
    with open(out_oanim_path, "wb") as f:
        f.write(header)
        f.write(slot_table)
        f.write(frames_bytes)
        f.write(ann_bytes)

    total_bytes = len(header) + len(slot_table) + len(frames_bytes) + len(ann_bytes)
    return {
        "duration": round(duration, 6),
        "fps": OANIM_TARGET_FPS,
        "frames": num_frames,
        "numFrames": num_frames,
        "numBones": num_bones,
        "flags": flags,
        "looping": is_looping,
        "srcTracks": info.num_transform_tracks,
        "annotations": [{"time": round(t, 4), "text": b.decode("utf-8")} for t, b in anns],
        "bytes": total_bytes,
    }


def _worker_convert(args: Tuple) -> Tuple[str, Optional[Dict], Optional[str]]:
    stem, hkx_path, out_path, is_looping, sky_pelvis_height_m, bind_inv, extra_anns = args
    try:
        meta = convert_single_hkx(
            hkx_path, out_path, is_looping, sky_pelvis_height_m, bind_inv, extra_anns
        )
        return stem, meta, None
    except Exception as e:
        return stem, None, f"{hkx_path}: {e}"


# ---------------------------------------------------------------------------
# Binary .oanim Round-Trip Verification
# ---------------------------------------------------------------------------

def verify_oanim_file(path: str) -> Tuple[int, int, int, float]:
    """Read back a written .oanim file byte-for-byte and verify exact structural integrity."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 48:
        raise ValueError(f"{path}: truncated header ({len(data)} bytes)")
    magic, ver, flags, dur, fps, nframes, nbones, nann, pelv_h, r0, r1, r2, r3 = struct.unpack_from(
        "<4sIIffIHHf4I", data, 0
    )
    assert magic == OANIM_MAGIC, f"Bad magic {magic!r}"
    assert ver == OANIM_VERSION, f"Bad version {ver}"
    assert nframes >= 1, f"Bad numFrames {nframes}"
    assert nbones in (52, 56), f"Unexpected numBones {nbones}"
    assert (r0, r1, r2, r3) == (0, 0, 0, 0), "Non-zero reserved fields"

    off = 48
    slots = struct.unpack_from(f"<{nbones}I", data, off)
    off += nbones * 4
    assert slots[0] == 0, "Slot 0 must be PELVIS"

    frame_stride = 12 + 16 + nbones * 8
    off += nframes * frame_stride
    assert off <= len(data), f"{path}: truncated frame data"

    for _ in range(nann):
        _, tlen = struct.unpack_from("<fH", data, off)
        off += 6
        _ = data[off:off + tlen].decode("utf-8")
        off += tlen
    assert off == len(data), f"{path}: trailing bytes ({len(data) - off})"
    return nframes, nbones, nann, dur


def _worker_verify_batch(paths: List[str]) -> Tuple[int, Optional[str]]:
    for p in paths:
        try:
            verify_oanim_file(p)
        except Exception as e:
            return 0, f"{p}: {e}"
    return len(paths), None


# ---------------------------------------------------------------------------
# Path Exclusions & Animlist / Annotation Parsing Across All 10 Packs
# ---------------------------------------------------------------------------

def is_excluded_path(path: str) -> bool:
    """Strictly exclude behaviors, fomod, Nemesis_Engine, anim-objects, body textures, and Spawned FOMODs."""
    norm = path.replace("/", "\\").lower()
    parts = [p for p in norm.split("\\") if p]
    for p in parts:
        if p in ("behaviors", "fomod", "nemesis_engine", "anim-objects", "_zips"):
            return True
        if p in EXCLUDED_SPAWNED_DIRS:
            return True
    if "ocr_npcasset\\body" in norm:
        return True
    return False


def parse_animlist_file(
    txt_path: str,
) -> Tuple[Dict[str, bool], Dict[str, str], List[Tuple[str, str, bool]]]:
    """
    Parse any ATT_*_animlist.txt or FNIS_*_List.txt file.
    Returns:
      - stem_to_looping: lowercase event/stem -> is_looping (True unless -a flag)
      - stem_to_preferred_rel: lowercase stem -> normalized relative path from animlist
      - aliases: list of (alias_event_lower, target_hkx_stem_lower, is_looping)
    """
    stem_to_looping: Dict[str, bool] = {}
    stem_to_preferred_rel: Dict[str, str] = {}
    aliases: List[Tuple[str, str, bool]] = []

    if not os.path.isfile(txt_path):
        return stem_to_looping, stem_to_preferred_rel, aliases

    with open(txt_path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith("'") or s.startswith("#") or s.startswith("//"):
                continue
            parts = s.split()
            if len(parts) < 3 or not parts[-1].lower().endswith(".hkx"):
                continue
            rel = parts[-1].replace("/", "\\").lower()
            event_name = parts[-2].lower()
            flags_str = " ".join(parts[:-2]).lower()
            # FNIS/ATT flag "-a" (or "-a,Tn" or "-a,o") indicates non-looping acyclic animation
            is_looping = not bool(re.search(r"(?:^|[\s,-])a(?:$|[\s,])", flags_str)) and ("-a" not in flags_str)
            hkx_stem = os.path.splitext(os.path.basename(rel))[0].lower()

            stem_to_looping[event_name] = is_looping
            if event_name == hkx_stem:
                stem_to_looping[hkx_stem] = is_looping
                stem_to_preferred_rel[hkx_stem] = rel
            else:
                aliases.append((event_name, hkx_stem, is_looping))

    return stem_to_looping, stem_to_preferred_rel, aliases


def parse_ostim_animlist(anim_root: str) -> Tuple[Dict[str, bool], Dict[str, str], List[Tuple[str, str, bool]]]:
    """Backwards-compatible helper for base OStimNG ATT_OAnims_animlist.txt."""
    txt_path = os.path.join(anim_root, "ATT_OAnims_animlist.txt")
    return parse_animlist_file(txt_path)


def load_timed_annotations_json(json_path: str) -> Dict[str, List[Tuple[float, str]]]:
    """
    Parse OStim/assorted_patches annotations JSON files:
      {"<clip>.hkx": ["0.600000 OStimEvent.spankright,1", ...]}
    Returns lowercase stem -> list of (time_sec, text).
    """
    out: Dict[str, List[Tuple[float, str]]] = defaultdict(list)
    if not os.path.isfile(json_path):
        return out
    with open(json_path, "r", encoding="utf-8", errors="replace") as f:
        data = json.load(f)
    if not isinstance(data, dict):
        return out
    for k, vals in data.items():
        stem = os.path.splitext(os.path.basename(str(k)))[0].lower()
        if not isinstance(vals, list):
            continue
        for entry in vals:
            if not isinstance(entry, str):
                continue
            s = entry.strip()
            parts = s.split(None, 1)
            if len(parts) == 2:
                try:
                    t = float(parts[0])
                    out[stem].append((t, parts[1].strip()))
                except ValueError:
                    pass
    return out


# ---------------------------------------------------------------------------
# Multi-Pack Discovery & Registration
# ---------------------------------------------------------------------------

@dataclass
class ClipSpec:
    stem: str                                    # lowercase output .oanim stem
    hkx_path: str                                # absolute source .hkx path
    pack: str                                    # clean modpack label (OStim, Billyy, ...)
    source_rel: str                              # readable relative path for manifest
    is_looping: bool
    extra_annotations: Tuple[Tuple[float, str], ...] = ()


@dataclass
class SceneSource:
    scene_id: str                                # lowercase stem
    pack: str                                    # clean modpack label
    src_path: str                                # absolute path to source .json
    rel_subpath: str                             # relative subpath under scenes/<PackName>/
    data: Dict                                   # parsed JSON object


def _find_subdir_with(parent_dir: str, preferred_sub: str, marker: str) -> str:
    """
    Resolve a pack's content directory: first check parent_dir/preferred_sub,
    then parent_dir directly (if marker exists), then any single nested dir with marker.
    """
    cand = os.path.join(parent_dir, preferred_sub) if preferred_sub else parent_dir
    if os.path.isdir(cand) and (not marker or os.path.exists(os.path.join(cand, marker))):
        return cand
    if os.path.isdir(parent_dir):
        if not marker or os.path.exists(os.path.join(parent_dir, marker)):
            return parent_dir
        for entry in sorted(os.listdir(parent_dir)):
            sub = os.path.join(parent_dir, entry)
            if os.path.isdir(sub):
                if not marker or os.path.exists(os.path.join(sub, marker)):
                    return sub
                sub_data = os.path.join(sub, "Data")
                if os.path.isdir(sub_data) and os.path.exists(os.path.join(sub_data, marker)):
                    return sub_data
    return cand


def discover_all_pack_sources(
    ref_data: str,
    packs_dir: Optional[str],
    enabled_packs: Optional[Iterable[str]] = None,
) -> Tuple[
    Dict[str, ClipSpec],
    List[Tuple[str, str, str, bool]],  # aliases: (alias_stem, target_stem, pack, is_looping)
    List[SceneSource],
    List[Tuple[str, str]],             # icon roots: (pack, Interface/OStim root)
    List[Tuple[str, str]],             # sound roots: (pack, Sound/fx/OStim root)
    List[Tuple[str, str]],             # ostim data roots (non-scene JSONs): (pack, SKSE/Plugins/OStim root)
    List[Tuple[str, str]],             # translation roots: (pack, Interface/translations root)
    int,                               # total_source_hkx_scanned
    List[str],                         # skipped_dup_hkx
]:
    """
    Discover ALL HKX animations, animlists, annotations, scenes, icons, sounds,
    non-scene JSON metadata, and translations across base OStimNG + selected addon packs.
    """
    enabled_low: Optional[Set[str]] = (
        {str(p).strip().lower() for p in enabled_packs} if enabled_packs is not None else None
    )

    def pack_enabled(label: str) -> bool:
        return enabled_low is None or label.lower() in enabled_low
    clips: Dict[str, ClipSpec] = {}
    all_aliases: List[Tuple[str, str, str, bool]] = []
    scene_sources: List[SceneSource] = []
    icon_roots: List[Tuple[str, str]] = []
    sound_roots: List[Tuple[str, str]] = []
    ostim_data_roots: List[Tuple[str, str]] = []
    tr_roots: List[Tuple[str, str]] = []
    skipped_dups: List[str] = []
    total_hkx_scanned = 0

    def add_animlists_under(root_dir: str) -> Tuple[Dict[str, bool], Dict[str, str], List[Tuple[str, str, bool]]]:
        loop_map: Dict[str, bool] = {}
        pref_map: Dict[str, str] = {}
        al_list: List[Tuple[str, str, bool]] = []
        if not os.path.isdir(root_dir):
            return loop_map, pref_map, al_list
        for dirpath, dirnames, filenames in os.walk(root_dir):
            dirnames[:] = [d for d in sorted(dirnames) if not is_excluded_path(os.path.join(dirpath, d))]
            for fn in sorted(filenames):
                lfn = fn.lower()
                if not lfn.endswith(".txt"):
                    continue
                if "animlist" in lfn or lfn.startswith("fnis_"):
                    lm, pm, al = parse_animlist_file(os.path.join(dirpath, fn))
                    loop_map.update(lm)
                    pref_map.update(pm)
                    al_list.extend(al)
        return loop_map, pref_map, al_list

    def register_standard_hkx_tree(
        pack: str,
        hkx_root: str,
        base_for_rel: str,
        loop_map: Dict[str, bool],
        pref_map: Dict[str, str],
        extra_anns_by_stem: Optional[Dict[str, List[Tuple[float, str]]]] = None,
        allow_overwrite: bool = False,
    ) -> None:
        nonlocal total_hkx_scanned
        if not os.path.isdir(hkx_root):
            return
        hkx_files: List[str] = []
        for dirpath, dirnames, filenames in os.walk(hkx_root):
            dirnames[:] = [d for d in sorted(dirnames) if not is_excluded_path(os.path.join(dirpath, d))]
            for fn in sorted(filenames):
                if fn.lower().endswith(".hkx"):
                    fp = os.path.join(dirpath, fn)
                    if not is_excluded_path(fp):
                        hkx_files.append(fp)

        total_hkx_scanned += len(hkx_files)
        for hkx_path in hkx_files:
            rel = os.path.relpath(hkx_path, base_for_rel).replace("\\", "/")
            stem = os.path.splitext(os.path.basename(hkx_path))[0].lower()
            is_looping = loop_map.get(stem, True)
            anns = tuple(extra_anns_by_stem.get(stem, ())) if extra_anns_by_stem else ()

            if stem in clips:
                prev = clips[stem]
                if allow_overwrite:
                    # Patch overlay (e.g., assorted_patches/OARE) replaces HKX & merges annotations
                    merged_anns = tuple(prev.extra_annotations) + anns
                    clips[stem] = ClipSpec(
                        stem=stem,
                        hkx_path=hkx_path,
                        pack=pack,
                        source_rel=rel,
                        is_looping=loop_map.get(stem, prev.is_looping),
                        extra_annotations=merged_anns,
                    )
                else:
                    # Within same pack, prefer animlist-registered path if collision
                    pref = pref_map.get(stem, "")
                    rel_win_low = rel.replace("/", "\\").lower()
                    if pref and rel_win_low.endswith(pref.lstrip(".\\")):
                        skipped_dups.append(prev.source_rel)
                        clips[stem] = ClipSpec(stem, hkx_path, pack, rel, is_looping, anns)
                    else:
                        skipped_dups.append(rel)
            else:
                clips[stem] = ClipSpec(stem, hkx_path, pack, rel, is_looping, anns)

    def collect_scenes_from_dir(pack: str, scenes_dir: str, prefix_sub: str = "") -> List[SceneSource]:
        out: List[SceneSource] = []
        if not os.path.isdir(scenes_dir):
            return out
        for dirpath, dirnames, filenames in os.walk(scenes_dir):
            dirnames[:] = [d for d in sorted(dirnames) if not is_excluded_path(os.path.join(dirpath, d))]
            for fn in sorted(filenames):
                if not fn.lower().endswith(".json"):
                    continue
                fp = os.path.join(dirpath, fn)
                if is_excluded_path(fp):
                    continue
                rel = os.path.relpath(fp, scenes_dir).replace("\\", "/")
                if prefix_sub:
                    rel = f"{prefix_sub}/{rel}"
                sid = os.path.splitext(fn)[0].lower()
                try:
                    with open(fp, "r", encoding="utf-8-sig", errors="replace") as f:
                        data = json.load(f)
                except Exception:
                    data = {}
                if not isinstance(data, dict):
                    data = {}
                out.append(SceneSource(sid, pack, fp, rel, data))
        return out

    # =========================================================================
    # PACK 1: Base OStimNG -> modpack = "OStim"
    # =========================================================================
    if pack_enabled("OStim"):
        base_anim_root = os.path.join(ref_data, "meshes", "actors", "character", "animations", "OStim")
        lm, pm, al = add_animlists_under(base_anim_root)
        register_standard_hkx_tree("OStim", base_anim_root, base_anim_root, lm, pm)
        for ev, tgt, lp in al:
            all_aliases.append((ev, tgt, "OStim", lp))

        base_scenes_dir = os.path.join(ref_data, "SKSE", "Plugins", "OStim", "scenes")
        scene_sources.extend(collect_scenes_from_dir("OStim", base_scenes_dir))
    # Core OStim icons, sounds, metadata & translations are always included
    icon_roots.append(("OStim", os.path.join(ref_data, "Interface", "OStim")))
    sound_roots.append(("OStim", os.path.join(ref_data, "Sound", "fx", "OStim")))
    ostim_data_roots.append(("OStim", os.path.join(ref_data, "SKSE", "Plugins", "OStim")))
    tr_roots.append(("OStim", os.path.join(ref_data, "Interface", "translations")))

    if not packs_dir or not os.path.isdir(packs_dir):
        return (
            clips, all_aliases, scene_sources, icon_roots, sound_roots,
            ostim_data_roots, tr_roots, total_hkx_scanned, skipped_dups
        )

    ap_master = _find_subdir_with(
        os.path.join(packs_dir, "assorted_patches"),
        "assorted-packs-patches-master",
        "OARE",
    )

    # =========================================================================
    # PACKS 2-5: Tetherball Packs (Billyy, Anub, Leito, Nibbles) — Adapted chosen!
    # =========================================================================
    tetherball_packs = [
        ("Billyy", "billyys"),
        ("Anub", "anubs"),
        ("Leito", "leitos"),
        ("Nibbles", "nibbles"),
    ]
    for pack_label, folder in tetherball_packs:
        if not pack_enabled(pack_label):
            continue
        pdir = _find_subdir_with(os.path.join(packs_dir, folder), "", "meshes")
        if not os.path.isdir(pdir):
            continue
        meshes_dir = os.path.join(pdir, "meshes")
        lm, pm, al = add_animlists_under(meshes_dir)
        register_standard_hkx_tree(pack_label, meshes_dir, pdir, lm, pm)
        for ev, tgt, lp in al:
            all_aliases.append((ev, tgt, pack_label, lp))

        # Scenes live under SKSE/Plugins/OStim/<ModuleName>/scenes/...
        skse_ostim = os.path.join(pdir, "SKSE", "Plugins", "OStim")
        if os.path.isdir(skse_ostim):
            for mod_name in sorted(os.listdir(skse_ostim)):
                mod_path = os.path.join(skse_ostim, mod_name)
                if not os.path.isdir(mod_path) or is_excluded_path(mod_path):
                    continue
                mod_scenes = os.path.join(mod_path, "scenes")
                if os.path.isdir(mod_scenes):
                    scene_sources.extend(collect_scenes_from_dir(pack_label, mod_scenes, prefix_sub=mod_name))

        # Icons: Interface/OStim + hub-icons/ostim/Interface/OStim
        for ic_sub in (os.path.join("Interface", "OStim"), os.path.join("hub-icons", "ostim", "Interface", "OStim")):
            ic_dir = os.path.join(pdir, ic_sub)
            if os.path.isdir(ic_dir):
                icon_roots.append((pack_label, ic_dir))

    # =========================================================================
    # PACK 6: NCK30 -> modpack = "NCK30" (NCK30 + NCK30Adapted + NCK30Furniture; exclude NCK30Spawned)
    # =========================================================================
    if pack_enabled("NCK30"):
        nck_dir = _find_subdir_with(os.path.join(packs_dir, "nck30"), "", "NCK30")
        if os.path.isdir(nck_dir):
            for sub_mod in ("NCK30", "NCK30Adapted", "NCK30Furniture"):
                sub_path = os.path.join(nck_dir, sub_mod)
                if not os.path.isdir(sub_path):
                    continue
                lm, pm, al = add_animlists_under(os.path.join(sub_path, "meshes"))
                register_standard_hkx_tree("NCK30", os.path.join(sub_path, "meshes"), nck_dir, lm, pm)
                for ev, tgt, lp in al:
                    all_aliases.append((ev, tgt, "NCK30", lp))
                sc_dir = os.path.join(sub_path, "SKSE", "Plugins", "OStim", "scenes")
                if os.path.isdir(sc_dir):
                    scene_sources.extend(collect_scenes_from_dir("NCK30", sc_dir))

    # =========================================================================
    # PACK 7: Lovemaking Compendium -> modpack = "Lovemaking"
    # =========================================================================
    if pack_enabled("Lovemaking"):
        lmc_dir = _find_subdir_with(
            os.path.join(packs_dir, "lovemaking"),
            "Lovemaking-Compendium-for-OStim-Standalone-main",
            "meshes",
        )
        if os.path.isdir(lmc_dir):
            lm, pm, al = add_animlists_under(os.path.join(lmc_dir, "meshes"))
            register_standard_hkx_tree("Lovemaking", os.path.join(lmc_dir, "meshes"), lmc_dir, lm, pm)
            for ev, tgt, lp in al:
                all_aliases.append((ev, tgt, "Lovemaking", lp))
            sc_dir = os.path.join(lmc_dir, "SKSE", "Plugins", "OStim", "scenes")
            scene_sources.extend(collect_scenes_from_dir("Lovemaking", sc_dir))
            ostim_data_roots.append(("Lovemaking", os.path.join(lmc_dir, "SKSE", "Plugins", "OStim")))
            if os.path.isdir(os.path.join(lmc_dir, "Interface", "OStim")):
                icon_roots.append(("Lovemaking", os.path.join(lmc_dir, "Interface", "OStim")))

    # =========================================================================
    # PACK 8: OStim Community Resource -> modpack = "Community"
    # =========================================================================
    if pack_enabled("Community"):
        ocr_dir = _find_subdir_with(
            os.path.join(packs_dir, "community_resource"),
            os.path.join("OStim-Community-Resource-main", "Data"),
            "meshes",
        )
        if os.path.isdir(ocr_dir):
            lm, pm, al = add_animlists_under(os.path.join(ocr_dir, "meshes"))
            register_standard_hkx_tree("Community", os.path.join(ocr_dir, "meshes"), ocr_dir, lm, pm)
            for ev, tgt, lp in al:
                all_aliases.append((ev, tgt, "Community", lp))
            sc_dir = os.path.join(ocr_dir, "SKSE", "Plugins", "OStim", "scenes")
            scene_sources.extend(collect_scenes_from_dir("Community", sc_dir))
            ostim_data_roots.append(("Community", os.path.join(ocr_dir, "SKSE", "Plugins", "OStim")))

    # =========================================================================
    # PACK 9: OARE + assorted_patches/OARE overlay -> modpack = "OARE"
    # =========================================================================
    if pack_enabled("OARE"):
        oare_base = _find_subdir_with(
            os.path.join(packs_dir, "oare"),
            "OARE-for-OStim-SA-main",
            "meshes",
        )
        oare_patch = os.path.join(ap_master, "OARE")
        if os.path.isdir(oare_base):
            oare_anns = load_timed_annotations_json(os.path.join(oare_patch, "annotations.json"))
            lm, pm, al = add_animlists_under(os.path.join(oare_base, "meshes"))
            register_standard_hkx_tree("OARE", os.path.join(oare_base, "meshes"), oare_base, lm, pm, extra_anns_by_stem=oare_anns)
            for ev, tgt, lp in al:
                all_aliases.append((ev, tgt, "OARE", lp))

            # Overlay patched HKX files from assorted_patches/OARE (with annotations)
            if os.path.isdir(oare_patch):
                register_standard_hkx_tree(
                    "OARE", os.path.join(oare_patch, "meshes"), oare_patch, lm, pm,
                    extra_anns_by_stem=oare_anns, allow_overwrite=True,
                )

            # Overlay patched scenes from assorted_patches/OARE on top of base OARE scenes
            oare_scene_by_id: Dict[str, SceneSource] = {}
            for ss in collect_scenes_from_dir("OARE", os.path.join(oare_base, "SKSE", "Plugins", "OStim", "scenes")):
                oare_scene_by_id[ss.scene_id] = ss
            if os.path.isdir(os.path.join(oare_patch, "SKSE", "Plugins", "OStim", "scenes")):
                for ss in collect_scenes_from_dir("OARE", os.path.join(oare_patch, "SKSE", "Plugins", "OStim", "scenes")):
                    # Preserve valid base scene if patch file is an empty {} stub
                    if not ss.data and ss.scene_id in oare_scene_by_id:
                        continue
                    oare_scene_by_id[ss.scene_id] = ss
            scene_sources.extend(oare_scene_by_id.values())

            if os.path.isdir(os.path.join(oare_base, "Interface", "OStim")):
                icon_roots.append(("OARE", os.path.join(oare_base, "Interface", "OStim")))

    # =========================================================================
    # PACK 10: OSex Port (OStim-OSA-animations-port + skyrim_osex_se +
    #          skyrim_osex_se_plugin_dualwield + assorted_patches/OSA Vanilla & OSA Attire)
    #          -> modpack = "OSex"
    # =========================================================================
    if pack_enabled("OSex"):
        osex_dir = os.path.join(packs_dir, "osex_port")
        osa_master = _find_subdir_with(osex_dir, "OStim-OSA-animations-port-master", "Vanilla")
        se_master = os.path.join(osex_dir, "skyrim_osex_se-master", "Data")
        dw_master = os.path.join(osex_dir, "skyrim_osex_se_plugin_dualwield-master", "Data")
        ap_osa_van = os.path.join(ap_master, "OSA Vanilla")
        ap_osa_att = os.path.join(ap_master, "OSA Attire")

        if os.path.isdir(osa_master):
            # 1. Load OSex timed annotations from both osa_master and assorted_patches
            osex_anns: Dict[str, List[Tuple[float, str]]] = defaultdict(list)
            for ann_file in (
                os.path.join(osa_master, "annotations-vanilla.json"),
                os.path.join(osa_master, "annotations-attire.json"),
                os.path.join(ap_osa_van, "annotations.json"),
                os.path.join(ap_osa_att, "annotations.json"),
            ):
                for k, v in load_timed_annotations_json(ann_file).items():
                    osex_anns[k].extend(v)

            # 2. Parse OSex ATT animlists (for exact looping flags & expected event stems)
            osex_loop_map: Dict[str, bool] = {}
            osex_att_events: Set[str] = set()
            for mod_sub in ("Vanilla", "Attire", "DualWield"):
                lm, _, _ = add_animlists_under(os.path.join(osa_master, mod_sub, "meshes"))
                osex_loop_map.update(lm)
                osex_att_events.update(lm.keys())
            for ap_sub in (ap_osa_van, ap_osa_att):
                lm, _, _ = add_animlists_under(os.path.join(ap_sub, "meshes"))
                osex_loop_map.update(lm)
                osex_att_events.update(lm.keys())

            # Also parse FNIS lists in se_master & dw_master for looping flags & the 1 FNIS alias
            fnis_se_loop: Dict[str, bool] = {}
            fnis_se_aliases: List[Tuple[str, str, bool]] = []
            for src_root in (se_master, dw_master):
                lm, _, al = add_animlists_under(src_root)
                fnis_se_loop.update(lm)
                fnis_se_aliases.extend(al)

            # 3. Index all OSex HKX files (base se_master + dw_master by dash-suffix, plus
            #    patched exact-name HKXs from assorted_patches/OSA Vanilla & OSA Attire)
            osex_exact_hkx: Dict[str, Tuple[str, str]] = {}   # exact stem -> (path, rel)
            osex_suffix_hkx: Dict[str, Tuple[str, str, str]] = {}  # dash-suffix -> (orig_stem, path, rel)

            for src_root, tag in ((se_master, "skyrim_osex_se"), (dw_master, "skyrim_osex_dualwield")):
                if not os.path.isdir(src_root):
                    continue
                for dirpath, dirnames, filenames in os.walk(src_root):
                    dirnames[:] = [d for d in sorted(dirnames) if not is_excluded_path(os.path.join(dirpath, d))]
                    for fn in sorted(filenames):
                        if not fn.lower().endswith(".hkx"):
                            continue
                        fp = os.path.join(dirpath, fn)
                        if is_excluded_path(fp):
                            continue
                        total_hkx_scanned += 1
                        st = os.path.splitext(fn)[0].lower()
                        rel = f"{tag}/{os.path.relpath(fp, src_root).replace(os.sep, '/')}"
                        osex_exact_hkx[st] = (fp, rel)
                        if "-" in st:
                            suf = st.split("-", 1)[1]
                            if suf not in osex_suffix_hkx:
                                osex_suffix_hkx[suf] = (st, fp, rel)

            # Apply OSex FNIS alias (0sx0mf_ho-wuvvy+10ovh2jo_0 -> 0sx0mf_ho-wuvvy+10ov2hjo_0)
            for ev, tgt, lp in fnis_se_aliases:
                if tgt in osex_exact_hkx and "-" in ev:
                    fp, rel = osex_exact_hkx[tgt]
                    ev_suf = ev.split("-", 1)[1]
                    osex_suffix_hkx.setdefault(ev_suf, (tgt, fp, rel))
                    fnis_se_loop.setdefault(ev, lp)

            # Overlay patched HKX files from assorted_patches/OSA Vanilla & OSA Attire (highest priority!)
            for ap_sub, tag in ((ap_osa_van, "patch_osa_vanilla"), (ap_osa_att, "patch_osa_attire")):
                if not os.path.isdir(ap_sub):
                    continue
                for dirpath, dirnames, filenames in os.walk(ap_sub):
                    dirnames[:] = [d for d in sorted(dirnames) if not is_excluded_path(os.path.join(dirpath, d))]
                    for fn in sorted(filenames):
                        if not fn.lower().endswith(".hkx"):
                            continue
                        fp = os.path.join(dirpath, fn)
                        if is_excluded_path(fp):
                            continue
                        total_hkx_scanned += 1
                        st = os.path.splitext(fn)[0].lower()
                        rel = f"{tag}/{os.path.relpath(fp, ap_sub).replace(os.sep, '/')}"
                        osex_exact_hkx[st] = (fp, rel)

            # 4. Collect OSex scenes (base Vanilla, Attire, DualWield + BadBoys/BadGirls/Wizard
            #    so dead Nexus-only scenes are transparently filtered & reported; overlay OSA Vanilla & OSA Attire patches)
            osex_scene_by_id: Dict[str, SceneSource] = {}
            for mod_sub in ("Vanilla", "Attire", "DualWield", "BadBoys", "BadGirls", "Wizard"):
                sc_dir = os.path.join(osa_master, mod_sub, "SKSE", "Plugins", "OStim", "scenes")
                for ss in collect_scenes_from_dir("OSex", sc_dir):
                    osex_scene_by_id[ss.scene_id] = ss
            for ap_sub in (ap_osa_van, ap_osa_att):
                sc_dir = os.path.join(ap_sub, "SKSE", "Plugins", "OStim", "scenes")
                for ss in collect_scenes_from_dir("OSex", sc_dir):
                    if not ss.data and ss.scene_id in osex_scene_by_id:
                        continue
                    osex_scene_by_id[ss.scene_id] = ss
            scene_sources.extend(osex_scene_by_id.values())

            # Gather all osex_<mod>_<suffix> stems referenced by OSex scenes + ATT animlists + exact patched HKXs
            desired_osex_stems: Set[str] = set(osex_att_events)
            for st in osex_exact_hkx:
                if st.startswith("osex_"):
                    desired_osex_stems.add(st)
            for ss in osex_scene_by_id.values():
                actors = ss.data.get("actors", [])
                n_act = len(actors)
                for sp in ss.data.get("speeds", []):
                    ab = sp.get("animation", "")
                    if not ab or not ab.lower().startswith("osex_"):
                        continue
                    for i in range(n_act):
                        desired_osex_stems.add(f"{ab}_{i}".lower())
                    for a in actors:
                        if isinstance(a, dict) and isinstance(a.get("animationIndex"), int):
                            desired_osex_stems.add(f"{ab}_{a['animationIndex']}".lower())

            # Resolve each osex_<mod>_<suffix> stem to its source HKX
            for st in sorted(desired_osex_stems):
                if st in clips:
                    continue
                hkx_fp: Optional[str] = None
                hkx_rel: str = ""
                orig_fnis_stem: Optional[str] = None

                if st in osex_exact_hkx:
                    hkx_fp, hkx_rel = osex_exact_hkx[st]
                else:
                    # Match osex_<mod>_<suffix> -> 0Sx...-<suffix>.hkx case-insensitively
                    parts = st.split("_", 2)
                    if len(parts) == 3 and parts[0] == "osex":
                        suf = parts[2]
                        hit = osex_suffix_hkx.get(suf)
                        if hit is not None:
                            orig_fnis_stem, hkx_fp, hkx_rel = hit

                if hkx_fp is None:
                    continue

                is_looping = osex_loop_map.get(st, fnis_se_loop.get(orig_fnis_stem or st, True))
                anns = tuple(osex_anns.get(st, ()))
                clips[st] = ClipSpec(
                    stem=st,
                    hkx_path=hkx_fp,
                    pack="OSex",
                    source_rel=hkx_rel,
                    is_looping=is_looping,
                    extra_annotations=anns,
                )

            if os.path.isdir(os.path.join(osa_master, "Interface", "OStim")):
                icon_roots.append(("OSex", os.path.join(osa_master, "Interface", "OStim")))

    return (
        clips,
        all_aliases,
        scene_sources,
        icon_roots,
        sound_roots,
        ostim_data_roots,
        tr_roots,
        total_hkx_scanned,
        skipped_dups,
    )


# ---------------------------------------------------------------------------
# Scene Normalization, Tetherball Hub Merging & Coverage Filtering
# ---------------------------------------------------------------------------

def _classify_tt_hub_pack(scene_id: str, first_pack: str) -> str:
    """Assign a clean pack label to a Tetherball tt_*.json hub."""
    sid = scene_id.lower()
    if "_anub" in sid or sid.endswith("_anubs"):
        return "Anub"
    if "_billyy" in sid:
        return "Billyy"
    if "_leito" in sid:
        return "Leito"
    if "_nibbles" in sid:
        return "Nibbles"
    if "_nck30" in sid:
        return "NCK30"
    # Shared cross-pack Tetherball hub (e.g. tt_fm, tt_f, tt_f_regular) -> OStim
    return "OStim"


def _resolve_actor_clip_stem(scene: Dict, speed_idx: int, actor_slot: int, available_anims: Set[str]) -> Optional[str]:
    """Match C++ GraphTable::animFileFor exact fallback resolution."""
    speeds = scene.get("speeds", [])
    actors = scene.get("actors", [])
    if not speeds or speed_idx < 0 or speed_idx >= len(speeds):
        return None
    eff_speed = speed_idx
    anim_idx = actor_slot
    if 0 <= actor_slot < len(actors) and isinstance(actors[actor_slot], dict):
        a = actors[actor_slot]
        if a.get("singleSpeed"):
            eff_speed = 0
        if isinstance(a.get("animationIndex"), int) and a["animationIndex"] >= 0:
            anim_idx = a["animationIndex"]
    base = str(speeds[eff_speed].get("animation", "")).lower()
    if not base:
        return None
    stem = f"{base}_{anim_idx}"
    if stem in available_anims:
        return stem
    alt0 = f"{str(speeds[0].get('animation', '')).lower()}_{anim_idx}"
    if alt0 in available_anims:
        return alt0
    if anim_idx != actor_slot:
        alt_slot = f"{base}_{actor_slot}"
        if alt_slot in available_anims:
            return alt_slot
    return None


def _nav_dedup_key(nv: Dict) -> Tuple[str, str, str]:
    return (
        str(nv.get("origin", "")).lower(),
        str(nv.get("destination", "")).lower(),
        str(nv.get("description", "")).lower(),
    )


def process_and_write_scenes(
    scene_sources: List[SceneSource],
    out_dir: str,
    available_anims: Set[str],
) -> Tuple[Dict[str, Dict], List[Dict], int, int]:
    """
    1. Deduplicate & merge Tetherball manualHubs/tt_*.json across modules/packs.
    2. Normalize "modpack" to clean 10-pack labels.
    3. Filter out speeds with missing animation clips and exclude scenes with 0 valid speeds.
    4. Materialize reverse "origin" navigations into forward "destination" edges so C++
       GraphTable natively navigates into all 10 packs & merged Tetherball hubs!
    5. Prune dead destinations pointing to excluded packs (e.g. BadBoys/BadGirls/Wizard).
    6. Write cleanly to dist/OStimGTA/data/scenes/<PackName>/<subpath>.json.

    Returns: (pack_stats, skipped_scenes_list, merged_hub_count, materialized_origin_edges)
    """
    # Step A: Deduplicate scenes (merging navigations on tt_*.json hubs)
    merged_scenes: Dict[str, SceneSource] = {}
    tt_merge_count = 0

    for ss in scene_sources:
        sid = ss.scene_id
        if sid not in merged_scenes:
            data_copy = json.loads(json.dumps(ss.data))
            if sid.startswith("tt_"):
                hub_pack = _classify_tt_hub_pack(sid, ss.pack)
                # Put shared tt_ hubs cleanly under manualHubs/
                idx_mh = ss.rel_subpath.lower().find("manualhubs/")
                clean_rel = ss.rel_subpath[idx_mh:] if idx_mh >= 0 else f"manualHubs/{os.path.basename(ss.src_path)}"
                merged_scenes[sid] = SceneSource(sid, hub_pack, ss.src_path, clean_rel, data_copy)
            else:
                merged_scenes[sid] = SceneSource(sid, ss.pack, ss.src_path, ss.rel_subpath, data_copy)
        else:
            existing = merged_scenes[sid]
            if sid.startswith("tt_"):
                tt_merge_count += 1
                # Merge navigations arrays cleanly without duplicating edges
                ex_navs = existing.data.setdefault("navigations", [])
                seen_keys = {_nav_dedup_key(n) for n in ex_navs if isinstance(n, dict)}
                for nv in ss.data.get("navigations", []):
                    if not isinstance(nv, dict):
                        continue
                    k = _nav_dedup_key(nv)
                    if k not in seen_keys:
                        seen_keys.add(k)
                        ex_navs.append(dict(nv))
                # Merge tags if any
                ex_tags = existing.data.setdefault("tags", [])
                ex_tag_low = {str(t).lower() for t in ex_tags}
                for t in ss.data.get("tags", []):
                    if str(t).lower() not in ex_tag_low:
                        ex_tag_low.add(str(t).lower())
                        ex_tags.append(t)
            else:
                # Non-tt collision: later overlay wins (already handled for OARE/OSex)
                merged_scenes[sid] = SceneSource(sid, ss.pack, ss.src_path, ss.rel_subpath, json.loads(json.dumps(ss.data)))

    # Step B: Validate animation coverage per scene & normalize modpack
    playable: Dict[str, SceneSource] = {}
    skipped: List[Dict] = []

    for sid, ss in sorted(merged_scenes.items()):
        d = ss.data
        if not isinstance(d, dict) or not d:
            skipped.append({"pack": ss.pack, "sceneId": sid, "reason": "empty_json", "missing": []})
            continue
        actors = d.get("actors", [])
        speeds = d.get("speeds", [])
        if not isinstance(actors, list) or len(actors) == 0:
            skipped.append({"pack": ss.pack, "sceneId": sid, "reason": "no_actors", "missing": []})
            continue
        if not isinstance(speeds, list) or len(speeds) == 0:
            skipped.append({"pack": ss.pack, "sceneId": sid, "reason": "no_speeds", "missing": []})
            continue

        valid_speeds = []
        missing_for_scene: List[str] = []
        for si, sp in enumerate(speeds):
            if not isinstance(sp, dict) or not sp.get("animation"):
                continue
            ok_spd = True
            for ai in range(len(actors)):
                resolved = _resolve_actor_clip_stem(d, si, ai, available_anims)
                if resolved is None:
                    ok_spd = False
                    ab = sp.get("animation", "")
                    a_idx = actors[ai].get("animationIndex", ai) if isinstance(actors[ai], dict) else ai
                    if a_idx is None:
                        a_idx = ai
                    missing_for_scene.append(f"{ab}_{a_idx}".lower())
            if ok_spd:
                valid_speeds.append(sp)

        if not valid_speeds:
            skipped.append({
                "pack": ss.pack,
                "sceneId": sid,
                "reason": "missing_clips",
                "missing": sorted(set(missing_for_scene))[:8],
            })
            continue

        d["speeds"] = valid_speeds
        if "defaultSpeed" in d and isinstance(d["defaultSpeed"], int):
            d["defaultSpeed"] = max(0, min(d["defaultSpeed"], len(valid_speeds) - 1))
        d["modpack"] = ss.pack
        playable[sid] = ss

    # Step C: Materialize reverse "origin" navigations into forward "destination" edges
    #         so C++ GraphTable (which reads nav["destination"]) connects ALL 10 packs!
    materialized_edges = 0
    for sid, ss in sorted(playable.items()):
        d = ss.data
        navs = d.get("navigations", [])
        if not isinstance(navs, list):
            continue
        for nv in navs:
            if not isinstance(nv, dict):
                continue
            orig_raw = nv.get("origin")
            if not orig_raw or nv.get("destination"):
                continue
            orig_id = str(orig_raw).lower()
            if orig_id not in playable:
                continue
            target_scene = playable[orig_id].data
            target_navs = target_scene.setdefault("navigations", [])
            # Check if target already has a forward destination edge to sid
            already = any(
                isinstance(tn, dict) and str(tn.get("destination", "")).lower() == sid
                for tn in target_navs
            )
            if not already:
                fwd_nav: Dict = {
                    "destination": os.path.splitext(os.path.basename(ss.src_path))[0],
                    "description": nv.get("description") or d.get("name") or sid,
                }
                if nv.get("icon"):
                    fwd_nav["icon"] = nv["icon"]
                if "priority" in nv:
                    fwd_nav["priority"] = nv["priority"]
                target_navs.append(fwd_nav)
                materialized_edges += 1

    # Step D: Prune dead navigation destinations pointing to excluded/missing scenes
    playable_ids = set(playable.keys())
    for sid, ss in playable.items():
        d = ss.data
        navs = d.get("navigations")
        if isinstance(navs, list):
            clean_navs = []
            for nv in navs:
                if not isinstance(nv, dict):
                    continue
                dest = nv.get("destination")
                if dest and str(dest).lower() not in playable_ids:
                    continue
                clean_navs.append(nv)
            d["navigations"] = clean_navs

    # Step E: Clear dist/OStimGTA/data/scenes and write normalized scenes under <PackName>/...
    scenes_out_root = os.path.join(out_dir, "data", "scenes")
    if os.path.isdir(scenes_out_root):
        shutil.rmtree(scenes_out_root)
    os.makedirs(scenes_out_root, exist_ok=True)

    pack_stats: Dict[str, Dict] = {}
    used_out_paths: Set[str] = set()

    for sid, ss in sorted(playable.items()):
        d = ss.data
        pack = ss.pack
        st = pack_stats.setdefault(pack, {
            "total": 0, "1P": 0, "2P": 0, "3P": 0, "4P": 0, "5P+": 0,
            "furniture": 0, "transitions": 0, "hubs": 0, "bytes": 0,
        })
        st["total"] += 1
        n_act = len(d.get("actors", []))
        if n_act == 1:
            st["1P"] += 1
        elif n_act == 2:
            st["2P"] += 1
        elif n_act == 3:
            st["3P"] += 1
        elif n_act == 4:
            st["4P"] += 1
        elif n_act >= 5:
            st["5P+"] += 1

        furn = str(d.get("furniture", "")).strip().lower()
        if furn and furn not in ("none", "ground"):
            st["furniture"] += 1
        if d.get("destination") or d.get("isTransition"):
            st["transitions"] += 1
        if sid.startswith("tt_") or d.get("noRandomSelection"):
            st["hubs"] += 1

        out_path = os.path.join(scenes_out_root, pack, ss.rel_subpath.replace("/", os.sep))
        out_low = out_path.lower()
        if out_low in used_out_paths:
            base_noext, ext = os.path.splitext(out_path)
            out_path = f"{base_noext}_{sid}{ext}"
            out_low = out_path.lower()
        used_out_paths.add(out_low)

        os.makedirs(os.path.dirname(out_path), exist_ok=True)
        payload = json.dumps(d, ensure_ascii=False, indent=2)
        with open(out_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(payload)
        st["bytes"] += os.path.getsize(out_path)

    return pack_stats, skipped, tt_merge_count, materialized_edges


# ---------------------------------------------------------------------------
# Supporting Asset Packaging (Icons, Sounds, Non-Scene OStim JSONs, Translations)
# ---------------------------------------------------------------------------

def convert_dds_icons_multi(
    icon_roots: List[Tuple[str, str]],
    out_dir: str,
    max_size: int = 128,
) -> Tuple[int, int, int, int]:
    """
    Convert all .dds/.png icons from all pack Interface/OStim roots -> out_dir/icons/
    as RGBA PNG (<=128x128), preserving relative paths and skipping duplicate icons.
    """
    dst_root = os.path.join(out_dir, "icons")
    seen_rel: Set[str] = set()
    converted = 0
    resized = 0
    skipped_dups = 0
    total_bytes = 0

    for _, src_root in icon_roots:
        if not os.path.isdir(src_root):
            continue
        files = sorted(
            glob.glob(os.path.join(src_root, "**", "*.dds"), recursive=True)
            + glob.glob(os.path.join(src_root, "**", "*.png"), recursive=True)
        )
        for src_path in files:
            rel = os.path.relpath(src_path, src_root)
            rel_png = os.path.splitext(rel)[0] + ".png"
            key = rel_png.replace("\\", "/").lower()
            if key in seen_rel:
                skipped_dups += 1
                continue
            seen_rel.add(key)

            dst_path = os.path.join(dst_root, rel_png)
            os.makedirs(os.path.dirname(dst_path), exist_ok=True)
            with Image.open(src_path) as im:
                rgba = im.convert("RGBA")
                w, h = rgba.size
                if w > max_size or h > max_size:
                    rgba.thumbnail((max_size, max_size), Image.Resampling.LANCZOS)
                    resized += 1
                rgba.save(dst_path, format="PNG", optimize=True)
                total_bytes += os.path.getsize(dst_path)
                converted += 1

    return converted, resized, skipped_dups, total_bytes


def copy_sounds_multi(sound_roots: List[Tuple[str, str]], out_dir: str) -> Tuple[int, int]:
    """Copy all .wav sounds from all Sound/fx/OStim/ roots -> out_dir/sounds/."""
    dst_root = os.path.join(out_dir, "sounds")
    seen: Set[str] = set()
    copied = 0
    total_bytes = 0
    for _, src_root in sound_roots:
        if not os.path.isdir(src_root):
            continue
        for src_path in sorted(glob.glob(os.path.join(src_root, "**", "*.wav"), recursive=True)):
            rel = os.path.relpath(src_path, src_root)
            k = rel.replace("\\", "/").lower()
            if k in seen:
                continue
            seen.add(k)
            dst_path = os.path.join(dst_root, rel)
            os.makedirs(os.path.dirname(dst_path), exist_ok=True)
            shutil.copy2(src_path, dst_path)
            total_bytes += os.path.getsize(dst_path)
            copied += 1
    return copied, total_bytes


def copy_ostim_nonscene_json_multi(
    ostim_data_roots: List[Tuple[str, str]],
    out_dir: str,
) -> Tuple[Dict[str, int], int]:
    """Merge non-scene OStim JSON directories (actions, facial expressions, etc.) -> out_dir/data/."""
    dst_root = os.path.join(out_dir, "data")
    target_subdirs = [
        "actions",
        "action tags",
        "facial expressions",
        "furniture types",
        "sequences",
        "voice sets",
        "options",
        "actor properties",
        "equip objects",
        "events",
    ]
    counts: Dict[str, int] = {}
    total_bytes = 0

    for sub in target_subdirs:
        seen_rel: Set[str] = set()
        for _, src_root in ostim_data_roots:
            src_sub = os.path.join(src_root, sub)
            if not os.path.isdir(src_sub):
                continue
            for src_path in sorted(glob.glob(os.path.join(src_sub, "**", "*.json"), recursive=True)):
                rel = os.path.relpath(src_path, src_root)
                k = rel.replace("\\", "/").lower()
                if k in seen_rel:
                    continue
                seen_rel.add(k)
                dst_path = os.path.join(dst_root, rel)
                os.makedirs(os.path.dirname(dst_path), exist_ok=True)
                shutil.copy2(src_path, dst_path)
                total_bytes += os.path.getsize(dst_path)
                counts[sub] = counts.get(sub, 0) + 1

    return counts, total_bytes


def copy_translations_multi(tr_roots: List[Tuple[str, str]], out_dir: str) -> Tuple[int, int]:
    """Copy & transcode OStim translation files (UTF-16LE -> clean UTF-8) into out_dir/translations/."""
    dst_root = os.path.join(out_dir, "translations")
    os.makedirs(dst_root, exist_ok=True)
    seen: Set[str] = set()
    copied = 0
    total_bytes = 0

    for _, src_root in tr_roots:
        if not os.path.isdir(src_root):
            continue
        for src_path in sorted(glob.glob(os.path.join(src_root, "*.txt"))):
            bn = os.path.basename(src_path)
            if bn.lower() in seen:
                continue
            seen.add(bn.lower())
            with open(src_path, "rb") as f:
                raw = f.read()
            if raw.startswith(b"\xff\xfe") or raw.startswith(b"\xfe\xff"):
                text = raw.decode("utf-16")
            elif raw.startswith(b"\xef\xbb\xbf"):
                text = raw.decode("utf-8-sig")
            else:
                text = raw.decode("utf-8", errors="replace")
            text = text.replace("\r\n", "\n").replace("\r", "\n")
            dst_path = os.path.join(dst_root, bn)
            with open(dst_path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            total_bytes += os.path.getsize(dst_path)
            copied += 1
    return copied, total_bytes


def verify_scene_animation_coverage(data_dir: str, manifest_anims: Dict[str, Dict]) -> Tuple[int, List[str]]:
    """Verify EVERY speed & actor animation referenced in emitted scene JSONs exists in manifest."""
    scenes_dir = os.path.join(data_dir, "scenes")
    scene_files = sorted(glob.glob(os.path.join(scenes_dir, "**", "*.json"), recursive=True))
    available = set(manifest_anims.keys())
    checked_refs = 0
    missing: List[str] = []

    for sf in scene_files:
        with open(sf, "r", encoding="utf-8") as f:
            scene = json.load(f)
        actors = scene.get("actors", [])
        speeds = scene.get("speeds", [])
        for si in range(len(speeds)):
            for ai in range(len(actors)):
                checked_refs += 1
                if _resolve_actor_clip_stem(scene, si, ai, available) is None:
                    ab = speeds[si].get("animation", "")
                    missing.append(f"{os.path.relpath(sf, scenes_dir)} -> {ab}_{ai}".lower())
    return checked_refs, missing


def _hash_extra_anns(extra_anns: Sequence[Tuple[float, str]]) -> str:
    if not extra_anns:
        return ""
    h = hashlib.sha1()
    for t, txt in extra_anns:
        h.update(f"{t:.4f}:{txt}\n".encode("utf-8"))
    return h.hexdigest()[:12]


# ---------------------------------------------------------------------------
# Main Pipeline Orchestrator (Programmatic API + CLI)
# ---------------------------------------------------------------------------

def _check_cancel(cancel_event: Optional[threading.Event]) -> None:
    if cancel_event is not None and cancel_event.is_set():
        raise ConversionCancelled("Conversion cancelled by user")


def run_conversion(
    ref_data: str,
    packs_dir: Optional[str],
    out_dir: str,
    enabled_packs: Optional[Iterable[str]] = None,
    progress_cb: Optional[Callable[[str, int, int, str], None]] = None,
    log_cb: Optional[Callable[[str], None]] = None,
    workers: Optional[int] = None,
    force: bool = False,
    skip_anims: bool = False,
    cancel_event: Optional[threading.Event] = None,
) -> Dict:
    """
    Programmatic entry point for converting OStimNG + selected addon packs to OStimGTA.

    Args:
        ref_data: Path to OStimNG/data (base OStimNG).
        packs_dir: Path to directory containing unpacked addon packs (or None).
        out_dir: Output directory (e.g., <mods>/OStimGTA).
        enabled_packs: Optional iterable/set of pack names (e.g. {"OStim", "OARE"}).
                       None means all discovered packs. assorted_patches is automatically
                       applied whenever OARE or OSex is enabled and present in packs_dir.
        progress_cb: Optional callback(stage, current, total, message).
        log_cb: Optional callback(line) for log output. Defaults to print().
        workers: Number of parallel worker processes (default: CPU count).
        force: Ignore incremental manifest cache and re-convert all clips.
        skip_anims: Skip .hkx -> .oanim conversion and reuse existing manifest.
        cancel_event: Optional threading.Event for safe cancellation.

    Returns:
        Summary dict with stats (total_playable, pack_stats, verified_files, elapsed, ...).
    """
    def log(msg: str = "") -> None:
        if log_cb is not None:
            log_cb(msg)
        else:
            print(msg, flush=True)

    def prog(stage: str, current: int, total: int, message: str) -> None:
        if progress_cb is not None:
            progress_cb(stage, current, total, message)

    t_start = time.perf_counter()
    ref_data_abs = os.path.abspath(ref_data)
    packs_dir_abs = os.path.abspath(packs_dir) if packs_dir and os.path.isdir(packs_dir) else None
    out_dir_abs = os.path.abspath(out_dir)
    n_workers = max(1, int(workers if workers is not None else (os.cpu_count() or 4)))

    base_anim_root = os.path.join(ref_data_abs, "meshes", "actors", "character", "animations", "OStim")
    out_anims_dir = os.path.join(out_dir_abs, "animations")
    os.makedirs(out_dir_abs, exist_ok=True)

    enabled_list = sorted(set(enabled_packs)) if enabled_packs is not None else None

    log("=== OStimNG Multi-Pack -> OStimGTA Asset Conversion Pipeline ===")
    log(f"Base Ref:   {ref_data_abs}")
    log(f"Packs Dir:  {packs_dir_abs or '(disabled)'}")
    log(f"Packs:      {', '.join(enabled_list) if enabled_list is not None else 'ALL'}")
    log(f"Output Dir: {out_dir_abs}")
    log(f"Workers:    {n_workers} | Force rebuild: {force}\n")

    # Step 1: Verify vectorized B-spline math & build canonical Skyrim bind pose
    _check_cancel(cancel_event)
    prog("bind_pose", 0, 1, "Building canonical Skyrim bind pose...")
    log("[1/7] Verifying vectorized B-spline evaluator & building canonical Skyrim bind pose...")
    verify_vectorized_bspline(base_anim_root)
    bind = build_canonical_bind_pose(base_anim_root)
    diag_report_path = os.path.join(out_dir_abs, "bind_pose_verification.md")
    run_bind_pose_diagnostics(base_anim_root, bind, diag_report_path)
    log("      Vectorized B-spline check: PASS (< 1e-11 max error)")
    log(f"      Canonical skyPelvisHeight: {bind.sky_pelvis_height_m:.6f} m")
    log("      Standing & Missionary FK sanity checks: ALL PASS\n")
    prog("bind_pose", 1, 1, "Bind pose verified")

    # Step 2: Discover selected packs (HKX, animlists, annotations, scenes, icons, metadata)
    _check_cancel(cancel_event)
    prog("discover", 0, 1, "Discovering pack assets...")
    log("[2/7] Discovering assets across base OStimNG + selected packs...")
    (
        clips,
        all_aliases,
        scene_sources,
        icon_roots,
        sound_roots,
        ostim_data_roots,
        tr_roots,
        total_hkx_scanned,
        skipped_dups,
    ) = discover_all_pack_sources(ref_data_abs, packs_dir_abs, enabled_packs=enabled_list)

    pack_clip_counts = Counter(c.pack for c in clips.values())
    log(f"      Source .hkx scanned (excl. behaviors/fomod/Nemesis/Spawned): {total_hkx_scanned:,}")
    log(f"      Unique target clips to bake: {len(clips):,} (+ {len(all_aliases)} animlist aliases)")
    log(f"      Per-pack clips: { {p: pack_clip_counts[p] for p in PACK_ORDER if pack_clip_counts[p]} }")
    log(f"      Source scene JSONs discovered: {len(scene_sources):,}\n")
    prog("discover", 1, 1, f"Found {len(clips):,} clips, {len(scene_sources):,} scenes")

    # Step 3: Convert all .hkx -> .oanim (with incremental cache support)
    _check_cancel(cancel_event)
    manifest_anims: Dict[str, Dict] = {}
    manifest_path = os.path.join(out_anims_dir, "manifest.json")
    prev_manifest_anims: Dict[str, Dict] = {}
    if not force and os.path.isfile(manifest_path):
        try:
            with open(manifest_path, "r", encoding="utf-8") as mf:
                prev_m = json.load(mf)
            if prev_m.get("version") == OANIM_VERSION and isinstance(prev_m.get("animations"), dict):
                prev_manifest_anims = prev_m["animations"]
        except Exception:
            prev_manifest_anims = {}

    verified_files = 0
    alias_count = 0
    if not skip_anims:
        log("[3/7] Converting Havok .hkx animations to .oanim v1...")
        t_anim = time.perf_counter()
        os.makedirs(out_anims_dir, exist_ok=True)

        tasks = []
        reused_count = 0
        for stem, cs in sorted(clips.items()):
            out_path = os.path.join(out_anims_dir, f"{stem}.oanim")
            st_stat = os.stat(cs.hkx_path)
            ann_h = _hash_extra_anns(cs.extra_annotations)

            prev = prev_manifest_anims.get(stem)
            if (
                not force
                and prev is not None
                and os.path.isfile(out_path)
                and prev.get("srcSize") == st_stat.st_size
                and prev.get("srcMtimeNs") == st_stat.st_mtime_ns
                and prev.get("looping") == cs.is_looping
                and prev.get("annHash", "") == ann_h
                and prev.get("frames") is not None
            ):
                prev["pack"] = cs.pack
                prev["sourceRel"] = cs.source_rel
                manifest_anims[stem] = prev
                reused_count += 1
            else:
                tasks.append((
                    stem,
                    cs.hkx_path,
                    out_path,
                    cs.is_looping,
                    bind.sky_pelvis_height_m,
                    bind.bind_inv_quat_by_slot,
                    cs.extra_annotations,
                ))

        log(f"      Incremental cache reused: {reused_count:,} | To convert now: {len(tasks):,}")
        prog("convert", 0, max(1, len(tasks)), f"Converting 0 / {len(tasks):,} clips (cached: {reused_count:,})")

        errors: List[str] = []

        def _record_result(stem: str, meta: Optional[Dict], err: Optional[str]) -> None:
            if err:
                errors.append(err)
            else:
                assert meta is not None
                cs = clips[stem]
                st_stat = os.stat(cs.hkx_path)
                meta["path"] = f"animations/{stem}.oanim"
                meta["pack"] = cs.pack
                meta["sourceRel"] = cs.source_rel
                meta["srcSize"] = st_stat.st_size
                meta["srcMtimeNs"] = st_stat.st_mtime_ns
                meta["annHash"] = _hash_extra_anns(cs.extra_annotations)
                manifest_anims[stem] = meta

        if tasks:
            use_pool = n_workers > 1 and len(tasks) >= 4
            pool_failed = False
            if use_pool:
                try:
                    with ProcessPoolExecutor(max_workers=n_workers) as pool:
                        futs = [pool.submit(_worker_convert, t) for t in tasks]
                        done = 0
                        last_ui = 0.0
                        for fut in as_completed(futs):
                            if cancel_event is not None and cancel_event.is_set():
                                for f in futs:
                                    f.cancel()
                                pool.shutdown(wait=False, cancel_futures=True)
                                raise ConversionCancelled("Conversion cancelled by user")
                            stem, meta, err = fut.result()
                            done += 1
                            _record_result(stem, meta, err)
                            now = time.perf_counter()
                            if now - last_ui >= 0.15 or done == len(tasks):
                                last_ui = now
                                rate = done / max(now - t_anim, 0.001)
                                prog("convert", done, len(tasks), f"{done:,} / {len(tasks):,} ({rate:.0f} clips/s)")
                            if done % 500 == 0 or done == len(tasks):
                                rate = done / max(now - t_anim, 0.001)
                                log(f"      Progress: {done:,}/{len(tasks):,} ({rate:.0f} clips/s)...")
                except ConversionCancelled:
                    raise
                except Exception as pool_exc:
                    # Safe fallback for frozen/restricted environments where multiprocessing spawn fails
                    log(f"      [WARN] ProcessPool unavailable ({pool_exc}); falling back to single-process...")
                    pool_failed = True
                    errors.clear()

            if not use_pool or pool_failed:
                done = 0
                last_ui = 0.0
                for t in tasks:
                    _check_cancel(cancel_event)
                    if t[0] in manifest_anims:
                        done += 1
                        continue
                    stem, meta, err = _worker_convert(t)
                    done += 1
                    _record_result(stem, meta, err)
                    now = time.perf_counter()
                    if now - last_ui >= 0.15 or done == len(tasks):
                        last_ui = now
                        rate = done / max(now - t_anim, 0.001)
                        prog("convert", done, len(tasks), f"{done:,} / {len(tasks):,} ({rate:.0f} clips/s)")
                    if done % 500 == 0 or done == len(tasks):
                        rate = done / max(now - t_anim, 0.001)
                        log(f"      Progress: {done:,}/{len(tasks):,} ({rate:.0f} clips/s)...")

        if errors:
            log(f"      DECODE ERRORS ({len(errors)}):")
            for e in errors[:25]:
                log(f"        {e}")
            raise RuntimeError(f"HKX decode failed for {len(errors)} file(s): {errors[0]}")

        _check_cancel(cancel_event)

        # Materialize event-name aliases (base OStim 9 + OARE 46 + any others)
        for alias_ev, target_stem, pack_lbl, is_looping in all_aliases:
            if alias_ev in manifest_anims or target_stem not in manifest_anims:
                continue
            src_oanim = os.path.join(out_anims_dir, f"{target_stem}.oanim")
            dst_oanim = os.path.join(out_anims_dir, f"{alias_ev}.oanim")
            shutil.copy2(src_oanim, dst_oanim)
            alias_meta = dict(manifest_anims[target_stem])
            alias_meta["path"] = f"animations/{alias_ev}.oanim"
            alias_meta["pack"] = pack_lbl
            alias_meta["aliasOf"] = target_stem
            manifest_anims[alias_ev] = alias_meta
            alias_count += 1

        # Remove any stale .oanim files not in manifest_anims
        valid_oanim_names = {f"{stem}.oanim" for stem in manifest_anims}
        stale_removed = 0
        for fn in os.listdir(out_anims_dir):
            if fn.lower().endswith(".oanim") and fn.lower() not in valid_oanim_names:
                os.remove(os.path.join(out_anims_dir, fn))
                stale_removed += 1

        # Parallel round-trip verify EVERY written .oanim file
        _check_cancel(cancel_event)
        log(f"      Verifying {len(manifest_anims):,} .oanim binary files...")
        prog("verify", 0, max(1, len(manifest_anims)), f"Verifying {len(manifest_anims):,} .oanim files...")
        all_oanim_paths = [os.path.join(out_anims_dir, f"{stem}.oanim") for stem in sorted(manifest_anims.keys())]
        if all_oanim_paths:
            chunk_size = max(1, len(all_oanim_paths) // max(1, n_workers * 2))
            chunks = [all_oanim_paths[i:i + chunk_size] for i in range(0, len(all_oanim_paths), chunk_size)]
            if n_workers > 1 and len(chunks) > 1:
                try:
                    with ProcessPoolExecutor(max_workers=n_workers) as pool:
                        for cnt, verr in pool.map(_worker_verify_batch, chunks):
                            _check_cancel(cancel_event)
                            if verr:
                                raise RuntimeError(f"Round-trip verification failed: {verr}")
                            verified_files += cnt
                            prog("verify", verified_files, len(all_oanim_paths), f"Verified {verified_files:,} / {len(all_oanim_paths):,}")
                except ConversionCancelled:
                    raise
                except RuntimeError:
                    raise
                except Exception:
                    verified_files = 0
                    for p in all_oanim_paths:
                        _check_cancel(cancel_event)
                        verify_oanim_file(p)
                        verified_files += 1
            else:
                for p in all_oanim_paths:
                    _check_cancel(cancel_event)
                    verify_oanim_file(p)
                    verified_files += 1
                prog("verify", verified_files, len(all_oanim_paths), f"Verified {verified_files:,} / {len(all_oanim_paths):,}")

        # Compute animation statistics
        total_anim_bytes = sum(m["bytes"] for m in manifest_anims.values())
        total_frames_out = sum(m["numFrames"] for m in manifest_anims.values())
        total_anns_out = sum(len(m["annotations"]) for m in manifest_anims.values())
        bones_52 = sum(1 for m in manifest_anims.values() if m["numBones"] == 52)
        bones_56 = sum(1 for m in manifest_anims.values() if m["numBones"] == 56)
        src_track_dist = Counter(m["srcTracks"] for m in manifest_anims.values())
        final_pack_clips = Counter(m["pack"] for m in manifest_anims.values())

        # Write compact-yet-clean manifest.json
        manifest = {
            "version": OANIM_VERSION,
            "fps": OANIM_TARGET_FPS,
            "skyPelvisHeight": round(bind.sky_pelvis_height_m, 6),
            "coordinateBasis": "Right=+X, Forward=+Y, Up=+Z, Ground=Z0, Units=meters",
            "tetherballVariant": "Adapted (verified ground/furniture Z alignment; Spawned excluded)",
            "boneSlots": [{"id": sid, "name": name} for sid, name, _, _ in CANONICAL_SLOTS],
            "totalSourceHkx": total_hkx_scanned,
            "uniqueClips": len(clips),
            "eventAliases": alias_count,
            "totalOanimFiles": verified_files,
            "packs": {p: final_pack_clips[p] for p in PACK_ORDER if final_pack_clips[p]},
            "srcTrackDistribution": {str(k): v for k, v in sorted(src_track_dist.items())},
            "animations": {k: manifest_anims[k] for k in sorted(manifest_anims.keys())},
        }
        with open(manifest_path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(manifest, f, separators=(",", ":"))

        dt_anim = time.perf_counter() - t_anim
        log(
            f"      Converted & verified {len(clips):,} unique clips (+ {alias_count} aliases = {verified_files:,} .oanim files, "
            f"stale removed={stale_removed}) in {dt_anim:.1f}s"
        )
        log(f"      Bone slot split: {bones_52:,} clips @ 52 bones, {bones_56:,} clips @ 56 bones (XPMSSE)")
        log(f"      Source track counts: {dict(sorted(src_track_dist.items()))}")
        log(f"      Total baked frames: {total_frames_out:,} | Annotations: {total_anns_out:,}")
        log(
            f"      Animations disk size: {total_anim_bytes / (1024*1024):.2f} MB "
            f"({total_anim_bytes / (1024*1024*1024):.3f} GB) + manifest.json ({os.path.getsize(manifest_path)/(1024*1024):.2f} MB)\n"
        )
    else:
        if os.path.isfile(manifest_path):
            with open(manifest_path, "r", encoding="utf-8") as mf:
                manifest_anims = json.load(mf)["animations"]

    # Step 4: Normalize, merge hubs, filter & emit scene JSONs
    _check_cancel(cancel_event)
    prog("scenes", 0, 1, "Processing scene JSONs & navigation graph...")
    log("[4/7] Normalizing scene JSONs, merging Tetherball hubs & materializing origin navigations...")
    pack_stats, skipped_scenes, tt_merges, mat_edges = process_and_write_scenes(
        scene_sources, out_dir_abs, set(manifest_anims.keys())
    )
    total_playable = sum(s["total"] for s in pack_stats.values())
    log(f"      Emitted {total_playable:,} playable scenes (merged {tt_merges} duplicate tt_* hub files, materialized {mat_edges:,} origin->destination edges)")
    log(f"      Skipped unplayable/empty scenes: {len(skipped_scenes)}")
    log("\n      Per-pack playable scene breakdown:")
    log(f"      {'Pack':<12s} | {'Clips':>6s} | {'Scenes':>6s} | {'1P':>4s} | {'2P':>5s} | {'3P':>4s} | {'4P':>4s} | {'5P+':>4s} | {'Furn':>5s} | {'Trans':>5s}")
    log("      " + "-" * 78)
    final_pack_clips = Counter(m.get("pack", "OStim") for m in manifest_anims.values())
    for p in PACK_ORDER:
        ps = pack_stats.get(p, {"total": 0, "1P": 0, "2P": 0, "3P": 0, "4P": 0, "5P+": 0, "furniture": 0, "transitions": 0})
        log(
            f"      {p:<12s} | {final_pack_clips[p]:6d} | {ps['total']:6d} | {ps['1P']:4d} | {ps['2P']:5d} | "
            f"{ps['3P']:4d} | {ps['4P']:4d} | {ps['5P+']:4d} | {ps['furniture']:5d} | {ps['transitions']:5d}"
        )
    log("")
    prog("scenes", 1, 1, f"Emitted {total_playable:,} scenes")

    if skipped_scenes:
        by_pack_reason = Counter((x["pack"], x["reason"]) for x in skipped_scenes)
        log(f"      Skipped scenes summary: {dict(by_pack_reason)}")
        for x in skipped_scenes[:15]:
            log(f"        SKIP [{x['pack']}] {x['sceneId']} ({x['reason']}) {x['missing'][:3]}")
        if len(skipped_scenes) > 15:
            log(f"        ... and {len(skipped_scenes) - 15} more (full list saved to skipped_scenes_report.json)")
        with open(os.path.join(out_dir_abs, "skipped_scenes_report.json"), "w", encoding="utf-8", newline="\n") as f:
            json.dump(skipped_scenes, f, indent=2)
        log("")

    # Step 5: Convert DDS/PNG icons across all packs (hub-icons/ostim for Tetherball)
    _check_cancel(cancel_event)
    prog("icons", 0, 1, "Converting UI icons to PNG...")
    log("[5/7] Converting UI icons across all packs to RGBA .png (max 128x128)...")
    n_icons, n_resized, n_dup_icons, icons_bytes = convert_dds_icons_multi(icon_roots, out_dir_abs, max_size=128)
    log(f"      Converted {n_icons:,} unique icons ({n_resized:,} resized, {n_dup_icons:,} duplicates skipped), {icons_bytes / (1024*1024):.2f} MB\n")
    prog("icons", 1, 1, f"Converted {n_icons:,} icons")

    # Step 6: Copy WAV sounds, merge non-scene OStim JSON data, transcode translations
    _check_cancel(cancel_event)
    prog("assets", 0, 1, "Copying sounds, metadata & translations...")
    log("[6/7] Merging WAV sounds, OStim metadata JSONs & UTF-8 translations...")
    n_wav, wav_bytes = copy_sounds_multi(sound_roots, out_dir_abs)
    json_counts, json_bytes = copy_ostim_nonscene_json_multi(ostim_data_roots, out_dir_abs)
    n_tr, tr_bytes = copy_translations_multi(tr_roots, out_dir_abs)
    log(f"      WAV sounds: {n_wav:,} files ({wav_bytes / (1024*1024):.2f} MB)")
    log(f"      Non-scene OStim JSONs ({sum(json_counts.values()):,} files, {json_bytes / (1024*1024):.2f} MB): {json_counts}")
    log(f"      Translations transcoded to UTF-8: {n_tr:,} files ({tr_bytes / 1024:.1f} KB)\n")
    prog("assets", 1, 1, "Assets merged")

    # Step 7: Final cross-check of ALL emitted scene animation references
    _check_cancel(cancel_event)
    prog("crosscheck", 0, 1, "Cross-checking scene animation coverage...")
    log("[7/7] Cross-checking EVERY speed & actor reference in ALL emitted scenes...")
    checked_refs, missing_refs = verify_scene_animation_coverage(os.path.join(out_dir_abs, "data"), manifest_anims)
    log(f"      Scene animation refs checked: {checked_refs:,} | Missing: {len(missing_refs)}")
    if missing_refs:
        for m in missing_refs[:15]:
            log(f"        MISSING: {m}")
        raise RuntimeError(f"Scene animation coverage check failed: {len(missing_refs)} missing ref(s)")

    # Compute total output size
    total_out_bytes = 0
    total_out_files = 0
    for root_d, _, fnames in os.walk(out_dir_abs):
        for fn in fnames:
            total_out_files += 1
            total_out_bytes += os.path.getsize(os.path.join(root_d, fn))

    elapsed = time.perf_counter() - t_start
    log(f"\n=== DONE in {elapsed:.1f}s ===")
    log(
        f"Total files in {out_dir_abs}: {total_out_files:,} "
        f"({total_out_bytes / (1024*1024):.2f} MB / {total_out_bytes / (1024*1024*1024):.3f} GB)"
    )
    prog("done", 1, 1, f"Done in {elapsed:.1f}s ({total_playable:,} scenes)")

    return {
        "elapsed": elapsed,
        "total_playable": total_playable,
        "pack_stats": pack_stats,
        "verified_files": verified_files,
        "unique_clips": len(clips),
        "aliases": alias_count,
        "total_out_files": total_out_files,
        "total_out_bytes": total_out_bytes,
    }


def main() -> None:
    ap = argparse.ArgumentParser(description="Convert OStimNG + all 9 addon packs to OStimGTA format")
    ap.add_argument("--ref-data", default=DEFAULT_REF_DATA, help="Path to _ref/OStimNG/data")
    ap.add_argument(
        "--packs-dir",
        default=DEFAULT_PACKS_DIR,
        help="Path to _ref/packs (auto-enabled when present; pass '' to convert base OStimNG only)",
    )
    ap.add_argument("--out-dir", default=DEFAULT_OUT_DIR, help="Path to dist/OStimGTA")
    ap.add_argument(
        "--packs",
        default="",
        help="Optional comma-separated subset of packs to convert (e.g. OStim,OARE,Lovemaking). Empty = all.",
    )
    ap.add_argument("--workers", type=int, default=max(1, (os.cpu_count() or 8)), help="Parallel workers")
    ap.add_argument("--skip-anims", action="store_true", help="Skip .hkx -> .oanim conversion")
    ap.add_argument("--force", action="store_true", help="Force re-conversion of all .oanim files (ignore incremental cache)")
    args = ap.parse_args()

    enabled = [p.strip() for p in args.packs.split(",") if p.strip()] if args.packs else None
    try:
        run_conversion(
            ref_data=args.ref_data,
            packs_dir=args.packs_dir,
            out_dir=args.out_dir,
            enabled_packs=enabled,
            workers=args.workers,
            force=args.force,
            skip_anims=args.skip_anims,
        )
    except ConversionCancelled:
        print("Cancelled.", flush=True)
        sys.exit(130)
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr, flush=True)
        sys.exit(1)


if __name__ == "__main__":
    multiprocessing.freeze_support()
    main()
