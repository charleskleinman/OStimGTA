#!/usr/bin/env python3
"""
OStimGTA Automated Offline Animation QA & Clipping Regression Gate (Config C4).

Replicates the exact C++ math in src/skeleton_engine.h (Config C4):
  - Fix #1: 0-bias height-matched ContactRigCache spine lerp + UpperChest in kPartnerSegs (16 segs)
  - Fix #2: Height-proportional SKEL_Spine0..6 rotation blend against Skyrim knots (0.0855, 0.2794, 0.5024)
  - Fix #3: Post-spine target-shoulder clavicle alignment (w=0.85, scale-invariant M & F)
  - Fix #4: C1-smooth excess-penetration arm capsule avoidance (Forearm + Hand vs 7 partner capsules)
            with Skyrim-side radial normal & deflected elbow pole re-solve.

Usage:
    python tools/audit_animations.py --dist-dir dist/OStimGTA
    python tools/audit_animations.py --dist-dir dist/OStimGTA --pack Doggy --sample-frames 6 --workers 8
    python tools/audit_animations.py --dist-dir dist/OStimGTA --source-only --ref-dir _ref
        (no skeleton dump needed: reconstructed Skyrim pose of every clip vs FK of its source .hkx)
"""

import argparse
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor
import glob
import json
import math
import os
import struct
import sys
import time
import numpy as np

# ============================================================================
#  Exact C++ Constants from src/skeleton_engine.h
# ============================================================================
SLOT_PELVIS     = 0
SLOT_SPINE0     = 1
SLOT_SPINE1     = 2
SLOT_SPINE2     = 3
SLOT_NECK       = 4
SLOT_HEAD       = 5
SLOT_L_CLAVICLE = 6
SLOT_L_UPPERARM = 7
SLOT_L_FOREARM  = 8
SLOT_L_HAND     = 9
SLOT_R_CLAVICLE = 10
SLOT_R_UPPERARM = 11
SLOT_R_FOREARM  = 12
SLOT_R_HAND     = 13
SLOT_L_THIGH    = 14
SLOT_L_CALF     = 15
SLOT_L_FOOT     = 16
SLOT_L_TOE0     = 17
SLOT_R_THIGH    = 18
SLOT_R_CALF     = 19
SLOT_R_FOOT     = 20
SLOT_R_TOE0     = 21
CJOINT_L_PALM   = 22
CJOINT_R_PALM   = 23
CJOINT_HEAD_TOP = 24
K_CONTACT_JOINTS = 25

K_SKY_REST_OFF = np.array([
    [ 0.000000,  0.000000,  0.000000],  # 0:  PELVIS
    [-0.000045, -0.074837, +0.054192],  # 1:  SPINE0
    [-0.000099, -0.026777, +0.122080],  # 2:  SPINE1
    [-0.000146, -0.012198, +0.140387],  # 3:  SPINE2
    [-0.000359, +0.030540, +0.313366],  # 4:  NECK
    [-0.000199, +0.026671, +0.102187],  # 5:  HEAD
    [-0.024400, +0.110375, +0.268554],  # 6:  L_CLAVICLE
    [-0.161111, -0.108310, -0.050631],  # 7:  L_UPPERARM
    [-0.066933, -0.038404, -0.316941],  # 8:  L_FOREARM
    [-0.051836, +0.104524, -0.197326],  # 9:  L_HAND
    [+0.024979, +0.110375, +0.268554],  # 10: R_CLAVICLE
    [+0.161111, -0.108310, -0.050631],  # 11: R_UPPERARM
    [+0.066933, -0.038404, -0.316941],  # 12: R_FOREARM
    [+0.051836, +0.104524, -0.197326],  # 13: R_HAND
    [-0.094500, +0.000056, +0.000392],  # 14: L_THIGH
    [-0.024726, +0.045234, -0.505884],  # 15: L_CALF
    [-0.039613, -0.076753, -0.389828],  # 16: L_FOOT
    [-0.009709, +0.125146, -0.086256],  # 17: L_TOE0
    [+0.094500, +0.000056, +0.000392],  # 18: R_THIGH
    [+0.024726, +0.045234, -0.505884],  # 19: R_CALF
    [+0.039613, -0.076753, -0.389828],  # 20: R_FOOT
    [+0.009709, +0.125146, -0.086256],  # 21: R_TOE0
    [-0.013988, +0.017136, -0.112784],  # 22: L_PALM
    [+0.013988, +0.017136, -0.112784],  # 23: R_PALM
    [ 0.000000,  0.000000, +0.140000],  # 24: HEAD_TOP
], dtype=np.float64)

K_SKY_PARENT = [
    -1,  0,  1,  2,  3,  4,
     3,  6,  7,  8,
     3, 10, 11, 12,
     0, 14, 15, 16,
     0, 18, 19, 20,
     9, 13,  5,
]

# Fix #1: 16 partner contact segments (including UpperChest [SPINE2..NECK, r=0.135])
K_PARTNER_SEGS = [
    ("Head",       SLOT_HEAD,       CJOINT_HEAD_TOP, 0.110, False, -1),
    ("Neck",       SLOT_NECK,       SLOT_HEAD,       0.070, False, -1),
    ("UpperChest", SLOT_SPINE2,     SLOT_NECK,       0.135, False, -1),
    ("UpperTorso", SLOT_SPINE1,     SLOT_SPINE2,     0.140, False, -1),
    ("LowerTorso", SLOT_SPINE0,     SLOT_SPINE1,     0.130, False, -1),
    ("Pelvis",     SLOT_PELVIS,     SLOT_SPINE0,     0.150, False, -1),
    ("L_UArm",     SLOT_L_UPPERARM, SLOT_L_FOREARM,  0.070, False, -1),
    ("R_UArm",     SLOT_R_UPPERARM, SLOT_R_FOREARM,  0.070, False, -1),
    ("L_FArm",     SLOT_L_FOREARM,  SLOT_L_HAND,     0.060, True,   0),
    ("R_FArm",     SLOT_R_FOREARM,  SLOT_R_HAND,     0.060, True,   1),
    ("L_Hand",     SLOT_L_HAND,     CJOINT_L_PALM,   0.060, True,   0),
    ("R_Hand",     SLOT_R_HAND,     CJOINT_R_PALM,   0.060, True,   1),
    ("L_Thigh",    SLOT_L_THIGH,    SLOT_L_CALF,     0.110, False, -1),
    ("R_Thigh",    SLOT_R_THIGH,    SLOT_R_CALF,     0.110, False, -1),
    ("L_Calf",     SLOT_L_CALF,     SLOT_L_FOOT,     0.070, False, -1),
    ("R_Calf",     SLOT_R_CALF,     SLOT_R_FOOT,     0.070, False, -1),
]

# Probe limb segments tested against partner anatomical capsules (first 6 are Arm segments)
PROBE_SEGS = [
    ("L_UArm",  SLOT_L_UPPERARM, SLOT_L_FOREARM, 0.048),
    ("R_UArm",  SLOT_R_UPPERARM, SLOT_R_FOREARM, 0.048),
    ("L_FArm",  SLOT_L_FOREARM,  SLOT_L_HAND,    0.040),
    ("R_FArm",  SLOT_R_FOREARM,  SLOT_R_HAND,    0.040),
    ("L_Hand",  SLOT_L_HAND,     CJOINT_L_PALM,  0.032),
    ("R_Hand",  SLOT_R_HAND,     CJOINT_R_PALM,  0.032),
    ("L_Calf",  SLOT_L_CALF,     SLOT_L_FOOT,    0.052),
    ("R_Calf",  SLOT_R_CALF,     SLOT_R_FOOT,    0.052),
    ("L_Foot",  SLOT_L_FOOT,     SLOT_L_TOE0,    0.038),
    ("R_Foot",  SLOT_R_FOOT,     SLOT_R_TOE0,    0.038),
    ("Head",    SLOT_HEAD,       CJOINT_HEAD_TOP, 0.095),
]

K_CONTACT_SPECS = [
    ("skel_root",       None,         False, False),  # 0
    ("skel_spine_root", None,         True,  False),  # 1
    ("skel_pelvis",     None,         False, True ),  # 2
    ("skel_spine0",     None,         False, False),  # 3
    ("skel_spine1",     None,         False, False),  # 4
    ("skel_spine2",     None,         False, False),  # 5
    ("skel_spine3",     None,         False, False),  # 6
    ("skel_spine4",     None,         False, False),  # 7
    ("skel_spine5",     None,         False, False),  # 8
    ("skel_spine6",     None,         False, False),  # 9
    ("skel_neck0",      None,         False, False),  # 10
    ("skel_neck1",      None,         False, False),  # 11
    ("skel_neck2",      None,         False, False),  # 12
    ("skel_head",       None,         False, False),  # 13
    ("skel_l_clavicle", None,         False, False),  # 14
    ("skel_l_upperarm", None,         False, False),  # 15
    ("skel_l_forearm",  None,         False, False),  # 16
    ("skel_l_hand",     None,         False, False),  # 17
    ("skel_r_clavicle", None,         False, False),  # 18
    ("skel_r_upperarm", None,         False, False),  # 19
    ("skel_r_forearm",  None,         False, False),  # 20
    ("skel_r_hand",     None,         False, False),  # 21
    ("skel_l_thigh",    None,         False, False),  # 22
    ("skel_l_calf",     None,         False, False),  # 23
    ("skel_l_foot",     None,         False, False),  # 24
    ("skel_l_toe0",     "skel_l_toe", False, False),  # 25
    ("skel_r_thigh",    None,         False, False),  # 26
    ("skel_r_calf",     None,         False, False),  # 27
    ("skel_r_foot",     None,         False, False),  # 28
    ("skel_r_toe0",     "skel_r_toe", False, False),  # 29
]

SKY_SPINE_FRACS    = (0.0855, 0.2794, 0.5024, 1.0000)
SKY_LSHLDR_REL_HIP = np.array([-0.1858, -0.1118, +0.5342], dtype=np.float64)
SKY_RSHLDR_REL_HIP = np.array([+0.1858, -0.1118, +0.5342], dtype=np.float64)
CLAV_TARGET_W      = 0.85

SKY_LUARM_DIR  = np.array([-0.205190, -0.117731, -0.971615], dtype=np.float64)
SKY_RUARM_DIR  = np.array([+0.205190, -0.117731, -0.971615], dtype=np.float64)
SKY_LFARM_DIR  = np.array([-0.226125, +0.455965, -0.860792], dtype=np.float64)
SKY_RFARM_DIR  = np.array([+0.226125, +0.455965, -0.860792], dtype=np.float64)
SKY_LHAND_DIR  = np.array([-0.131281, +0.258857, -0.956953], dtype=np.float64)
SKY_RHAND_DIR  = np.array([+0.131281, +0.258857, -0.956953], dtype=np.float64)
SKY_LPALM_SIDE = np.array([+0.233422, +0.972265, +0.014668], dtype=np.float64)
SKY_RPALM_SIDE = np.array([-0.233422, +0.972265, +0.014668], dtype=np.float64)
SKY_HIP_TO_NECK = np.array([-0.001029, -0.131032, +0.991378], dtype=np.float64)

ID_Q = np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)

# Fix #5 (self-touch): also push the hand off its OWN pelvis + thighs in the Fix #4
# excess-penetration loop (excess over Skyrim only). Mirrors skeleton_engine.h.
ENABLE_SELF_CAPS = True

# Fix #6 (self-touch target): let a hand also take a positive contact target on the actor's OWN
# Pelvis / LowerTorso / L-R Thigh (never its own arms), so it lands where the Skyrim animator put
# it relative to its own body. Detection uses Skyrim poses, so it only engages when Skyrim itself
# had the hand near its own body; the weight curve gives the ~15 cm falloff. Mirrors skeleton_engine.h.
ENABLE_SELF_TARGET = True
SELF_SEG_IDX = (5, 4, 12, 13)  # K_PARTNER_SEGS: Pelvis, LowerTorso, L_Thigh, R_Thigh

# ============================================================================
#  Exact C++ Math Helpers (xyzw quaternions)
# ============================================================================
def qnorm(q):
    n = math.sqrt(float(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]))
    if n < 1e-12:
        return ID_Q.copy()
    return q / n

def qconj(q):
    return np.array([-q[0], -q[1], -q[2], q[3]], dtype=np.float64)

def qmul(a, b):
    return np.array([
        a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1],
        a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0],
        a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3],
        a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2],
    ], dtype=np.float64)

def qrot(q, v):
    tx = 2.0 * (q[1]*v[2] - q[2]*v[1])
    ty = 2.0 * (q[2]*v[0] - q[0]*v[2])
    tz = 2.0 * (q[0]*v[1] - q[1]*v[0])
    return np.array([
        v[0] + q[3]*tx + (q[1]*tz - q[2]*ty),
        v[1] + q[3]*ty + (q[2]*tx - q[0]*tz),
        v[2] + q[3]*tz + (q[0]*ty - q[1]*tx),
    ], dtype=np.float64)

def qslerp(a, b, t):
    dot = float(a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3])
    b2 = b
    if dot < 0.0:
        dot = -dot
        b2 = -b
    if dot > 0.9995:
        return qnorm(a + t * (b2 - a))
    dot = min(1.0, max(-1.0, dot))
    th0 = math.acos(dot)
    th = th0 * t
    sin_th = math.sin(th)
    sin_th0 = math.sin(th0)
    s0 = math.cos(th) - dot * sin_th / sin_th0
    s1 = sin_th / sin_th0
    return qnorm(s0 * a + s1 * b2)

def shortest_arc(a, b):
    na = float(np.linalg.norm(a))
    nb = float(np.linalg.norm(b))
    if na < 1e-7 or nb < 1e-7:
        return ID_Q.copy()
    a = a / na
    b = b / nb
    d = float(np.dot(a, b))
    if d > 0.999999:
        return ID_Q.copy()
    if d < -0.999999:
        ortho = np.array([1.0, 0.0, 0.0]) if abs(a[0]) < 0.9 else np.array([0.0, 1.0, 0.0])
        ax = np.cross(a, ortho)
        ax /= np.linalg.norm(ax)
        return np.array([ax[0], ax[1], ax[2], 0.0], dtype=np.float64)
    c = np.cross(a, b)
    return qnorm(np.array([c[0], c[1], c[2], 1.0 + d], dtype=np.float64))

def basis_cols_to_quat(R, F, U):
    m00, m01, m02 = R[0], F[0], U[0]
    m10, m11, m12 = R[1], F[1], U[1]
    m20, m21, m22 = R[2], F[2], U[2]
    tr = m00 + m11 + m22
    if tr > 0.0:
        s = math.sqrt(tr + 1.0) * 2.0
        q = np.array([(m21-m12)/s, (m02-m20)/s, (m10-m01)/s, 0.25*s], dtype=np.float64)
    elif m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2.0
        q = np.array([0.25*s, (m01+m10)/s, (m02+m20)/s, (m21-m12)/s], dtype=np.float64)
    elif m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2.0
        q = np.array([(m01+m10)/s, 0.25*s, (m12+m21)/s, (m02-m20)/s], dtype=np.float64)
    else:
        s = math.sqrt(1.0 + m22 - m00 - m11) * 2.0
        q = np.array([(m02+m20)/s, (m12+m21)/s, 0.25*s, (m10-m01)/s], dtype=np.float64)
    return qnorm(q)

def two_vec_align_quat(src_fwd, src_side, dst_fwd, dst_side):
    ns = float(np.linalg.norm(src_fwd))
    nd = float(np.linalg.norm(dst_fwd))
    if ns < 1e-6 or nd < 1e-6:
        return shortest_arc(src_fwd, dst_fwd)
    sx = src_fwd / ns
    dx = dst_fwd / nd
    sy = src_side - float(np.dot(src_side, sx)) * sx
    dy = dst_side - float(np.dot(dst_side, dx)) * dx
    nsy = float(np.linalg.norm(sy))
    ndy = float(np.linalg.norm(dy))
    if nsy < 1e-6 or ndy < 1e-6:
        return shortest_arc(src_fwd, dst_fwd)
    sy /= nsy
    dy /= ndy
    sz = np.cross(sx, sy)
    dz = np.cross(dx, dy)
    sz /= np.linalg.norm(sz)
    dz /= np.linalg.norm(dz)
    R0 = dx * sx[0] + dy * sy[0] + dz * sz[0]
    R1 = dx * sx[1] + dy * sy[1] + dz * sz[1]
    R2 = dx * sx[2] + dy * sy[2] + dz * sz[2]
    return basis_cols_to_quat(R0, R1, R2)

def smoothstep(e0, e1, x):
    denom = e1 - e0
    if abs(denom) <= 1e-8:
        return 0.0
    t = min(1.0, max(0.0, (x - e0) / denom))
    return t * t * (3.0 - 2.0 * t)

def closest_point_on_segment(p, a, b):
    ab = b - a
    l2 = float(ab[0]*ab[0] + ab[1]*ab[1] + ab[2]*ab[2])
    if l2 < 1e-10:
        return a.copy(), 0.0
    t = min(1.0, max(0.0, float(np.dot(p - a, ab)) / l2))
    return a + t * ab, t

def seg_seg_closest(p1, q1, p2, q2):
    d1 = q1 - p1
    d2 = q2 - p2
    r  = p1 - p2
    a  = float(np.dot(d1, d1))
    e  = float(np.dot(d2, d2))
    f  = float(np.dot(d2, r))
    eps = 1e-10
    if a <= eps and e <= eps:
        return float(np.linalg.norm(p1 - p2)), 0.0, 0.0, p1.copy(), p2.copy()
    if a <= eps:
        s = 0.0
        t = min(1.0, max(0.0, f / e))
    else:
        c = float(np.dot(d1, r))
        if e <= eps:
            t = 0.0
            s = min(1.0, max(0.0, -c / a))
        else:
            b = float(np.dot(d1, d2))
            denom = a * e - b * b
            if denom > 1e-12:
                s = min(1.0, max(0.0, (b * f - c * e) / denom))
            else:
                s = 0.0
            t = (b * s + f) / e
            if t < 0.0:
                t = 0.0
                s = min(1.0, max(0.0, -c / a))
            elif t > 1.0:
                t = 1.0
                s = min(1.0, max(0.0, (b - c) / a))
    c1 = p1 + s * d1
    c2 = p2 + t * d2
    return float(np.linalg.norm(c1 - c2)), s, t, c1, c2

def vec_angle_deg(a, b):
    na = float(np.linalg.norm(a))
    nb = float(np.linalg.norm(b))
    if na < 1e-7 or nb < 1e-7:
        return 0.0
    return math.degrees(math.acos(min(1.0, max(-1.0, float(np.dot(a, b) / (na * nb))))))

# ============================================================================
#  .oanim Loader
# ============================================================================
def load_oanim(path):
    if not os.path.isfile(path):
        return None
    try:
        with open(path, "rb") as f:
            raw_hdr = f.read(48)
            if len(raw_hdr) < 48:
                return None
            hdr = struct.unpack("<4sIIffIHHf4I", raw_hdr)
            if hdr[0] != b"OANM":
                return None
            if hdr[1] not in (1, 2):
                return None
            nFrames, nBones, skyH = hdr[5], hdr[6], hdr[8]
            if nFrames <= 0 or nBones <= 0 or nBones > 128:
                return None
            slots = struct.unpack(f"<{nBones}I", f.read(nBones * 4))
            rpos = np.zeros((nFrames, 3), dtype=np.float64)
            rrot = np.zeros((nFrames, 4), dtype=np.float64)
            qdelta = np.zeros((nFrames, 22, 4), dtype=np.float64)
            qdelta[:, :, 3] = 1.0
            has_slot = np.zeros(22, dtype=bool)
            slot_indices = []
            for bi, s in enumerate(slots):
                if s < 22:
                    has_slot[s] = True
                    slot_indices.append((bi, s))
            # v2 adds spine0Off[3] (Spine0 minus Pelvis, char space, meters) before the bone quats
            spine0_off = np.zeros((nFrames, 3), dtype=np.float64) if hdr[1] >= 2 else None
            q_off = 28 if spine0_off is None else 40
            stride = q_off + nBones * 8
            buf = f.read(nFrames * stride)
            if len(buf) < nFrames * stride:
                return None
            for fi in range(nFrames):
                off = fi * stride
                rpos[fi] = struct.unpack_from("<3f", buf, off)
                rrot[fi] = qnorm(np.array(struct.unpack_from("<4f", buf, off + 12), dtype=np.float64))
                if spine0_off is not None:
                    spine0_off[fi] = struct.unpack_from("<3f", buf, off + 28)
                for bi, s in slot_indices:
                    qx, qy, qz, qw = struct.unpack_from("<4h", buf, off + q_off + bi * 8)
                    qdelta[fi, s] = qnorm(np.array([qx, qy, qz, qw], dtype=np.float64) / 32767.0)
        if not (np.all(np.isfinite(rpos)) and np.all(np.isfinite(rrot)) and np.all(np.isfinite(qdelta))):
            return None
        if spine0_off is not None and not np.all(np.isfinite(spine0_off)):
            return None
        return {
            "nFrames": nFrames, "dur": hdr[3], "fps": hdr[4], "skyH": skyH,
            "rpos": rpos, "rrot": rrot, "qdelta": qdelta, "has_slot": has_slot,
            "version": hdr[1], "spine0_off": spine0_off,
        }
    except Exception:
        return None

# ============================================================================
#  Exact C4 GTA VI Skeleton Rig (1:1 Port of bindActorSkeleton in skeleton_engine.h)
# ============================================================================
class GTAC4Rig:
    """1:1 Python replica of Config C4 bindActorSkeleton + ContactRigCache."""
    def __init__(self, gta_json, leg_scale=1.0, torso_scale=None, s_own=1.027, name="Male"):
        if torso_scale is None:
            torso_scale = leg_scale
        self.name = name
        self.s_own = s_own
        self.bones = []
        self.name_to_idx = {}
        lower_keys = ("thigh", "calf", "foot", "toe", "knee", "heel", "ankle", "sole", "shin")
        for b in gta_json["bones"]:
            bi = dict(b)
            ln = b["name"].lower()
            bi["defQ"] = qnorm(np.array(b["defQ"], dtype=np.float64))
            sc = leg_scale if any(k in ln for k in lower_keys) or ln == "skel_root" else torso_scale
            bi["defT"] = np.array(b["defT"], dtype=np.float64) * sc
            bi["bindObjQ"] = qnorm(np.array(b["bindObjQ"], dtype=np.float64))
            bi["bindObjP"] = np.array(b["bindObjP"], dtype=np.float64)
            self.name_to_idx[ln] = bi["index"]
            self.bones.append(bi)

        done = set()
        def comp_bind(idx):
            if idx in done:
                return
            b = self.bones[idx]
            p = b["parent"]
            if p < 0 or p == idx:
                b["bindObjQ"] = b["defQ"].copy()
                b["bindObjP"] = b["defT"].copy()
            else:
                comp_bind(p)
                par = self.bones[p]
                b["bindObjQ"] = qnorm(qmul(par["bindObjQ"], b["defQ"]))
                b["bindObjP"] = par["bindObjP"] + qrot(par["bindObjQ"], b["defT"])
            done.add(idx)
        for i in range(len(self.bones)):
            comp_bind(i)

        gnd_raw = min(self.bones[self.name_to_idx["ik_l_foot"]]["bindObjP"][2],
                      self.bones[self.name_to_idx["ik_r_foot"]]["bindObjP"][2])
        dz = -1.000 - gnd_raw
        self.bones[self.name_to_idx["skel_root"]]["defT"][2] += dz
        for b in self.bones:
            b["bindObjP"] = b["bindObjP"] + np.array([0.0, 0.0, dz])

        self.qBasis = np.array(gta_json["basis"]["qBasis"], dtype=np.float64)
        self.qBasisInv = qconj(self.qBasis)
        U = np.array(gta_json["basis"]["up"], dtype=np.float64)

        iPelvis = self.find_bone("skel_pelvis")
        iHead   = self.find_bone("skel_head")
        iLThigh = self.find_bone("skel_l_thigh")
        iRThigh = self.find_bone("skel_r_thigh")
        iLIk    = self.find_bone("ik_l_foot")
        iRIk    = self.find_bone("ik_r_foot")
        iLipUp  = self.find_bone("fb_retargeting_c_lipupper")
        iLipLo  = self.find_bone("fb_retargeting_c_liplower")

        hipMidObj = 0.5 * (self.bones[iLThigh]["bindObjP"] + self.bones[iRThigh]["bindObjP"])
        self.hipToPelvChar = qrot(self.qBasisInv, self.bones[iPelvis]["bindObjP"] - hipMidObj)
        groundU = min(float(np.dot(self.bones[iLIk]["bindObjP"], U)),
                      float(np.dot(self.bones[iRIk]["bindObjP"], U)))
        self.gtaPelvisHeight = float(np.dot(self.bones[iPelvis]["bindObjP"], U)) - groundU
        self.hipToSole       = float(np.dot(hipMidObj, U)) - groundU
        self.bindHeadHeight  = float(np.dot(self.bones[iHead]["bindObjP"], U)) - groundU
        self.bindMouthHeight = 0.5 * (float(np.dot(self.bones[iLipUp]["bindObjP"], U)) +
                                      float(np.dot(self.bones[iLipLo]["bindObjP"], U))) - groundU

        mouthC = 0.5 * (qrot(self.qBasisInv, self.bones[iLipUp]["bindObjP"]) +
                        qrot(self.qBasisInv, self.bones[iLipLo]["bindObjP"]))
        headC  = qrot(self.qBasisInv, self.bones[iHead]["bindObjP"])
        self.headToMouthChar = mouthC - headC

        def to_gta_q(qc):
            return qnorm(qmul(qmul(self.qBasis, qc), self.qBasisInv))

        def two_vec_align_gta(ff, ft, sf, st, sky_f, sky_s):
            iff, ift = self.find_bone(ff), self.find_bone(ft)
            vf = self.bones[ift]["bindObjP"] - self.bones[iff]["bindObjP"]
            vf /= np.linalg.norm(vf)
            vf_c = qrot(self.qBasisInv, vf)
            isf, ist = self.find_bone(sf), self.find_bone(st)
            vs = self.bones[ist]["bindObjP"] - self.bones[isf]["bindObjP"]
            vs /= np.linalg.norm(vs)
            vs_c = qrot(self.qBasisInv, vs)
            return to_gta_q(two_vec_align_quat(vf_c, vs_c, sky_f, sky_s))

        qAlignLUArm = two_vec_align_gta("skel_l_upperarm", "skel_l_forearm", "skel_l_forearm", "skel_l_hand", SKY_LUARM_DIR, SKY_LFARM_DIR)
        qAlignRUArm = two_vec_align_gta("skel_r_upperarm", "skel_r_forearm", "skel_r_forearm", "skel_r_hand", SKY_RUARM_DIR, SKY_RFARM_DIR)
        qAlignLFArm = two_vec_align_gta("skel_l_forearm", "skel_l_hand", "skel_l_finger41", "skel_l_finger11", SKY_LFARM_DIR, SKY_LPALM_SIDE)
        qAlignRFArm = two_vec_align_gta("skel_r_forearm", "skel_r_hand", "skel_r_finger41", "skel_r_finger11", SKY_RFARM_DIR, SKY_RPALM_SIDE)
        qAlignLHand = two_vec_align_gta("skel_l_hand", "skel_l_finger21", "skel_l_finger41", "skel_l_finger11", SKY_LHAND_DIR, SKY_LPALM_SIDE)
        qAlignRHand = two_vec_align_gta("skel_r_hand", "skel_r_finger21", "skel_r_finger41", "skel_r_finger11", SKY_RHAND_DIR, SKY_RPALM_SIDE)

        # 0.50x spine bind-posture alignment
        iSpNeck = self.find_bone("skel_neck2")
        v_sp = self.bones[iSpNeck]["bindObjP"] - hipMidObj
        v_sp /= np.linalg.norm(v_sp)
        v_sp_c = qrot(self.qBasisInv, v_sp)
        q_sp_raw = shortest_arc(v_sp_c, SKY_HIP_TO_NECK)
        qAlignSpineGta = to_gta_q(qslerp(ID_Q, q_sp_raw, 0.50))
        self.qAlignSpineGta = qAlignSpineGta

        hipMidC = qrot(self.qBasisInv, hipMidObj)
        neck2C  = qrot(self.qBasisInv, self.bones[iSpNeck]["bindObjP"])
        torsoH  = float(neck2C[2] - hipMidC[2])

        spine_bis = [self.find_bone(f"skel_spine{i}") for i in range(7)]
        spine_bis = [bi for bi in spine_bis if bi >= 0]
        spinePivotObj = self.bones[spine_bis[0]]["bindObjP"] if spine_bis else hipMidObj

        # Fix #3: Post-spine target-shoulder clavicle alignment (w=0.85, scale-invariant)
        normH = min(1.25, max(0.75, 0.5 * (self.hipToSole / 0.981864 + self.bindMouthHeight / 1.6641)))
        def target_clav_align(clav_nm, uarm_nm, sky_shldr_rel):
            ic, iu = self.find_bone(clav_nm), self.find_bone(uarm_nm)
            v_raw_c = qrot(self.qBasisInv, self.bones[iu]["bindObjP"] - self.bones[ic]["bindObjP"])
            d_clav = self.bones[ic]["bindObjP"] - spinePivotObj
            clav_post = spinePivotObj + qrot(qAlignSpineGta, d_clav)
            clav_rel_c = qrot(self.qBasisInv, clav_post - hipMidObj)
            v_tgt_c = sky_shldr_rel * normH - clav_rel_c
            q_full = shortest_arc(v_raw_c, v_tgt_c)
            return to_gta_q(qslerp(ID_Q, q_full, CLAV_TARGET_W))

        qAlignLClav = target_clav_align("skel_l_clavicle", "skel_l_upperarm", SKY_LSHLDR_REL_HIP)
        qAlignRClav = target_clav_align("skel_r_clavicle", "skel_r_upperarm", SKY_RSHLDR_REL_HIP)

        self.qAlignBySlot = {
            SLOT_L_CLAVICLE: qAlignLClav, SLOT_R_CLAVICLE: qAlignRClav,
            SLOT_L_UPPERARM: qAlignLUArm, SLOT_R_UPPERARM: qAlignRUArm,
            SLOT_L_FOREARM:  qAlignLFArm, SLOT_R_FOREARM:  qAlignRFArm,
            SLOT_L_HAND:     qAlignLHand, SLOT_R_HAND:     qAlignRHand,
        }

        self.mapped_by_bone = {}
        direct_map = [
            (SLOT_PELVIS, "skel_pelvis", None), (SLOT_HEAD, "skel_head", None),
            (SLOT_L_CLAVICLE, "skel_l_clavicle", None), (SLOT_L_UPPERARM, "skel_l_upperarm", None),
            (SLOT_L_FOREARM, "skel_l_forearm", None), (SLOT_L_HAND, "skel_l_hand", None),
            (SLOT_R_CLAVICLE, "skel_r_clavicle", None), (SLOT_R_UPPERARM, "skel_r_upperarm", None),
            (SLOT_R_FOREARM, "skel_r_forearm", None), (SLOT_R_HAND, "skel_r_hand", None),
            (SLOT_L_THIGH, "skel_l_thigh", None), (SLOT_L_CALF, "skel_l_calf", None),
            (SLOT_L_FOOT, "skel_l_foot", None), (SLOT_L_TOE0, "skel_l_toe0", "skel_l_toe"),
            (SLOT_R_THIGH, "skel_r_thigh", None), (SLOT_R_CALF, "skel_r_calf", None),
            (SLOT_R_FOOT, "skel_r_foot", None), (SLOT_R_TOE0, "skel_r_toe0", "skel_r_toe"),
        ]
        for slot, p, fb in direct_map:
            bi = self.find_bone(p, fb)
            if bi >= 0:
                qa = self.qAlignBySlot.get(slot)
                qeff = qnorm(qmul(qa, self.bones[bi]["bindObjQ"])) if qa is not None else self.bones[bi]["bindObjQ"].copy()
                self.mapped_by_bone[bi] = (slot, slot, 0.0, qeff)

        # Fix #2: Height-proportional spine blend
        k0, k1, k2, _ = SKY_SPINE_FRACS
        for i, bi in enumerate(spine_bis):
            if torsoH > 0.05:
                pC = qrot(self.qBasisInv, self.bones[bi]["bindObjP"])
                hf = float(pC[2] - hipMidC[2]) / torsoH
                if hf <= k0:
                    sA, sB, bt = SLOT_SPINE0, SLOT_SPINE0, 0.0
                elif hf <= k1:
                    sA, sB, bt = SLOT_SPINE0, SLOT_SPINE1, (hf - k0) / (k1 - k0)
                elif hf <= k2:
                    sA, sB, bt = SLOT_SPINE1, SLOT_SPINE2, (hf - k1) / (k2 - k1)
                else:
                    sA, sB, bt = SLOT_SPINE2, SLOT_SPINE2, 0.0
            else:
                u = i / max(1, len(spine_bis) - 1)
                sA, sB, bt = (SLOT_SPINE0, SLOT_SPINE1, u * 2.0) if u <= 0.5 else (SLOT_SPINE1, SLOT_SPINE2, (u - 0.5) * 2.0)
            qeff = qnorm(qmul(qAlignSpineGta, self.bones[bi]["bindObjQ"]))
            self.mapped_by_bone[bi] = (sA, sB, bt, qeff)

        neck_bis = [self.find_bone(f"skel_neck{i}") for i in range(3)]
        neck_bis = [bi for bi in neck_bis if bi >= 0]
        for i, bi in enumerate(neck_bis):
            v = (i + 1) / len(neck_bis)
            self.mapped_by_bone[bi] = (SLOT_SPINE2, SLOT_NECK, v, self.bones[bi]["bindObjQ"].copy())

        # 30-node ContactRigCache
        self.nodes = []
        node_bi = [-1] * 30
        for k, (prim, fb, is_sp_root, is_pelv) in enumerate(K_CONTACT_SPECS):
            bi = self.find_bone(prim, fb)
            node_bi[k] = bi
            b = self.bones[bi]
            par_node = -1
            defT = b["defT"].copy()
            if k > 0:
                cur = b["parent"]
                steps = 0
                while cur >= 0 and steps < 32:
                    for j in range(k - 1, -1, -1):
                        if node_bi[j] == cur:
                            par_node = j
                            break
                    if par_node >= 0:
                        break
                    nxt = self.bones[cur]["parent"]
                    if nxt < 0 or nxt == cur:
                        break
                    cur = nxt
                    steps += 1
                if par_node >= 0:
                    pbi = node_bi[par_node]
                    if pbi != b["parent"]:
                        dObj = b["bindObjP"] - self.bones[pbi]["bindObjP"]
                        defT = qrot(qconj(self.bones[pbi]["bindObjQ"]), dObj)
            if bi in self.mapped_by_bone:
                sA, sB, bt, qeff = self.mapped_by_bone[bi]
            else:
                sA = SLOT_PELVIS if is_sp_root else 0
                sB, bt = sA, 0.0
                qeff = b["bindObjQ"].copy()
            self.nodes.append({
                "par": par_node, "bi": bi, "is_sp_root": is_sp_root, "is_pelv": is_pelv,
                "sA": sA, "sB": sB, "bt": bt, "defT": defT, "qEff": qeff,
            })

        # Fix #1: 0-bias ContactRigCache spine lerp table
        chain_nodes = [-1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]
        chain_z = [0.0]
        for cn_idx in chain_nodes[1:]:
            pC = qrot(self.qBasisInv, self.bones[self.nodes[cn_idx]["bi"]]["bindObjP"])
            chain_z.append(float(pC[2] - hipMidC[2]) / torsoH)
        self.spineMap = []
        for target_frac in SKY_SPINE_FRACS:
            placed = False
            for idx in range(len(chain_z) - 1):
                z0, z1 = chain_z[idx], chain_z[idx + 1]
                if z1 >= target_frac - 1e-6:
                    alp = min(1.0, max(0.0, (target_frac - z0) / max(1e-6, z1 - z0)))
                    self.spineMap.append((chain_nodes[idx], chain_nodes[idx + 1], alp))
                    placed = True
                    break
            if not placed:
                self.spineMap.append((chain_nodes[-1], chain_nodes[-1], 0.0))

        def palm_def_t(hand_bi, fnames):
            avg = np.mean([self.bones[self.find_bone(fn)]["bindObjP"] - self.bones[hand_bi]["bindObjP"] for fn in fnames], axis=0)
            return qrot(qconj(self.bones[hand_bi]["bindObjQ"]), avg)
        self.lPalmDefT = palm_def_t(node_bi[17], ["skel_l_finger11", "skel_l_finger21", "skel_l_finger31", "skel_l_finger41"])
        self.rPalmDefT = palm_def_t(node_bi[21], ["skel_r_finger11", "skel_r_finger21", "skel_r_finger31", "skel_r_finger41"])

        def bdist(iA, iB):
            return float(np.linalg.norm(self.bones[iB]["bindObjP"] - self.bones[iA]["bindObjP"]))
        self.armLenL = (bdist(node_bi[15], node_bi[16]), bdist(node_bi[16], node_bi[17]))
        self.armLenR = (bdist(node_bi[19], node_bi[20]), bdist(node_bi[20], node_bi[21]))
        self.headCrownOffset = 0.14 * (self.gtaPelvisHeight / 1.056)

    def find_bone(self, primary, fallback=None):
        if primary and primary.lower() in self.name_to_idx:
            return self.name_to_idx[primary.lower()]
        if fallback and fallback.lower() in self.name_to_idx:
            return self.name_to_idx[fallback.lower()]
        return -1

# ============================================================================
#  Exact C4 Pose Evaluators & Contact IK + Capsule Avoidance
# ============================================================================
def compute_deployed_scales(rigs, actor_scales, auto_scale=True, max_change=0.08):
    kSkyHipH   = 0.981864
    kSkyMouthH = 1.6641
    n = len(rigs)
    normH = [min(1.25, max(0.75, 0.5 * (r.hipToSole / kSkyHipH + r.bindMouthHeight / kSkyMouthH))) for r in rigs]
    sScene = [min(1.15, max(0.85, sc)) for sc in actor_scales]
    anchor = 0
    sceneScale = min(1.04, max(0.88, (rigs[anchor].s_own * normH[anchor]) / sScene[anchor]))
    entityScales = []
    if auto_scale and n >= 2:
        for i in range(n):
            if i == anchor:
                entityScales.append(rigs[i].s_own)
            else:
                fit = (sceneScale * sScene[i]) / normH[i]
                fit = min(rigs[i].s_own * (1.0 + max_change), max(rigs[i].s_own * (1.0 - max_change), fit))
                entityScales.append(min(1.25, max(0.80, fit)))
    else:
        for i in range(n):
            entityScales.append(rigs[i].s_own)
    return entityScales, sScene, sceneScale, normH

K_MAX_SPINE0_SLIDE = 0.08

def guess_spine0_off(oa, fi):
    hs = oa["has_slot"]
    qd = oa["qdelta"][fi]
    qPelv = qd[SLOT_PELVIS] if hs[SLOT_PELVIS] else oa["rrot"][fi]
    qSp0  = qd[SLOT_SPINE0] if hs[SLOT_SPINE0] else qPelv
    return qrot(qslerp(qPelv, qSp0, 0.5), K_SKY_REST_OFF[1])

def calc_gta_spine_shift(oa, fi, world_sc):
    """Mirror of calcGtaSpineShift: clamped SKEL_Spine_Root translation (char space, world-scale meters)."""
    if oa["spine0_off"] is None:
        return np.zeros(3, dtype=np.float64)
    d = oa["spine0_off"][fi] - guess_spine0_off(oa, fi)
    return d * (world_sc * min(1.0, K_MAX_SPINE0_SLIDE / max(float(np.linalg.norm(d)), 1e-6)))

def reconstruct_skyrim_pose(oa, fi, actor_scale):
    sc = actor_scale if actor_scale > 0.25 else 1.0
    out = np.zeros((K_CONTACT_JOINTS, 3), dtype=np.float64)
    out[0] = oa["rpos"][fi] * sc
    hs = oa["has_slot"]
    qd = oa["qdelta"][fi]
    rrot = oa["rrot"][fi]
    qPelv = qd[SLOT_PELVIS] if hs[SLOT_PELVIS] else rrot
    off0 = oa["spine0_off"][fi] if oa["spine0_off"] is not None else guess_spine0_off(oa, fi)
    out[1] = out[0] + off0 * sc
    for s in range(2, 22):
        p = K_SKY_PARENT[s]
        qP = qd[p] if hs[p] else qPelv
        out[s] = out[p] + qrot(qP, K_SKY_REST_OFF[s] * sc)
    qLH = qd[SLOT_L_HAND] if hs[SLOT_L_HAND] else qPelv
    qRH = qd[SLOT_R_HAND] if hs[SLOT_R_HAND] else qPelv
    qHd = qd[SLOT_HEAD]   if hs[SLOT_HEAD]   else rrot
    out[CJOINT_L_PALM]   = out[SLOT_L_HAND] + qrot(qLH, K_SKY_REST_OFF[CJOINT_L_PALM] * sc)
    out[CJOINT_R_PALM]   = out[SLOT_R_HAND] + qrot(qRH, K_SKY_REST_OFF[CJOINT_R_PALM] * sc)
    out[CJOINT_HEAD_TOP] = out[SLOT_HEAD]   + qrot(qHd, K_SKY_REST_OFF[CJOINT_HEAD_TOP] * sc)
    return out

def eval_gta_contact_fk(rig, oa, fi, entity_scale, actor_scale, scene_scale, q_ik=None):
    S = entity_scale
    worldSc = scene_scale * actor_scale
    rpos = oa["rpos"][fi]; rrot = oa["rrot"][fi]; qd = oa["qdelta"][fi]; hs = oa["has_slot"]
    pivChar = qrot(rrot, rig.hipToPelvChar * S)
    targetPelvChar = rpos * worldSc + pivChar

    nodeP = np.zeros((30, 3), dtype=np.float64)
    nodeQ = np.zeros((30, 4), dtype=np.float64)
    nodeP[0] = qrot(rig.qBasis, targetPelvChar)
    nodeQ[0] = rig.nodes[0]["qEff"]
    qPelvChar = qd[SLOT_PELVIS] if hs[SLOT_PELVIS] else rrot
    spShiftObj = qrot(rig.qBasis, calc_gta_spine_shift(oa, fi, worldSc))

    for k in range(1, 30):
        cn = rig.nodes[k]
        par = cn["par"] if cn["par"] >= 0 else 0
        nodeP[k] = nodeP[par] + qrot(nodeQ[par], cn["defT"] * S)
        if cn["is_sp_root"]:
            nodeP[k] = nodeP[k] + spShiftObj
        apply_rot = False
        qDeltaChar = None
        if cn["is_sp_root"] or cn["is_pelv"]:
            qDeltaChar = qPelvChar
            apply_rot = True
        else:
            sA, sB, bt = cn["sA"], cn["sB"], cn["bt"]
            if sA == sB:
                if hs[sA]:
                    qDeltaChar = qd[sA]; apply_rot = True
            else:
                if hs[sA] and hs[sB]:
                    qDeltaChar = qslerp(qd[sA], qd[sB], bt); apply_rot = True
                elif hs[sA]:
                    qDeltaChar = qd[sA]; apply_rot = True
                elif hs[sB]:
                    qDeltaChar = qd[sB]; apply_rot = True
        if apply_rot:
            if q_ik is not None and cn["sA"] == cn["sB"] and cn["sA"] in q_ik:
                qDeltaChar = qnorm(qmul(q_ik[cn["sA"]], qDeltaChar))
            qDeltaGta = qmul(qmul(rig.qBasis, qDeltaChar), rig.qBasisInv)
            nodeQ[k] = qnorm(qmul(qDeltaGta, cn["qEff"]))
        else:
            nodeQ[k] = cn["qEff"]

    out = np.zeros((K_CONTACT_JOINTS, 3), dtype=np.float64)
    def toC(p):
        return qrot(rig.qBasisInv, p)

    hipObj = 0.5 * (nodeP[22] + nodeP[26])
    out[SLOT_PELVIS] = toC(hipObj)
    for out_slot, (nA, nB, alp) in zip((SLOT_SPINE0, SLOT_SPINE1, SLOT_SPINE2, SLOT_NECK), rig.spineMap):
        pA = hipObj if nA < 0 else nodeP[nA]
        pB = hipObj if nB < 0 else nodeP[nB]
        out[out_slot] = toC((1.0 - alp) * pA + alp * pB)

    out[SLOT_HEAD] = toC(nodeP[13])
    for idx_j, idx_n in (
        (SLOT_L_CLAVICLE, 14), (SLOT_L_UPPERARM, 15), (SLOT_L_FOREARM, 16), (SLOT_L_HAND, 17),
        (SLOT_R_CLAVICLE, 18), (SLOT_R_UPPERARM, 19), (SLOT_R_FOREARM, 20), (SLOT_R_HAND, 21),
        (SLOT_L_THIGH, 22), (SLOT_L_CALF, 23), (SLOT_L_FOOT, 24), (SLOT_L_TOE0, 25),
        (SLOT_R_THIGH, 26), (SLOT_R_CALF, 27), (SLOT_R_FOOT, 28), (SLOT_R_TOE0, 29),
    ):
        out[idx_j] = toC(nodeP[idx_n])

    out[CJOINT_L_PALM] = toC(nodeP[17] + qrot(nodeQ[17], rig.lPalmDefT * S))
    out[CJOINT_R_PALM] = toC(nodeP[21] + qrot(nodeQ[21], rig.rPalmDefT * S))
    qHd = qd[SLOT_HEAD] if hs[SLOT_HEAD] else rrot
    out[CJOINT_HEAD_TOP] = out[SLOT_HEAD] + qrot(qHd, np.array([0.0, 0.0, rig.headCrownOffset * S]))
    return out

def build_eval_capsules(p, sc):
    hip  = 0.5 * (p[SLOT_L_THIGH] + p[SLOT_R_THIGH])
    neck = p[SLOT_NECK]
    p33  = hip + (1.0 / 3.0) * (neck - hip)
    p67  = hip + (2.0 / 3.0) * (neck - hip)
    return [
        ("Pelvis",     hip,                p33,                0.140 * sc),
        ("MidTorso",   p33,                p67,                0.130 * sc),
        ("UpperChest", p67,                neck,               0.125 * sc),
        ("Shoulders",  p[SLOT_L_UPPERARM], p[SLOT_R_UPPERARM], 0.090 * sc),
        ("Head",       p[SLOT_HEAD],       p[CJOINT_HEAD_TOP], 0.100 * sc),
        ("L_Thigh",    p[SLOT_L_THIGH],    p[SLOT_L_CALF],     0.090 * sc),
        ("R_Thigh",    p[SLOT_R_THIGH],    p[SLOT_R_CALF],     0.090 * sc),
        ("L_Calf",     p[SLOT_L_CALF],     p[SLOT_L_FOOT],     0.055 * sc),
        ("R_Calf",     p[SLOT_R_CALF],     p[SLOT_R_FOOT],     0.055 * sc),
    ]

def compute_capsule_avoid_push(c1_g, c2_g, d_g, c1_s, c2_s, excess):
    """Exact 1:1 port of computeCapsuleAvoidPush in src/skeleton_engine.h."""
    w_on = smoothstep(0.002, 0.012, excess)
    if w_on < 1e-4:
        return None, 0.0
    v_g = c1_g - c2_g
    v_s = c1_s - c2_s
    n_g = float(np.linalg.norm(v_g))
    n_s = float(np.linalg.norm(v_s))
    w_sky = smoothstep(0.008, 0.020, n_s)

    if w_sky > 1e-4:
        dir_s = v_s / n_s
        if n_g > 1e-4:
            dir_g = v_g / n_g
            dot_gs = float(np.dot(dir_g, dir_s))
            t_cross = smoothstep(0.35, -0.05, dot_gs)
            t_near  = smoothstep(0.025, 0.005, n_g)
            t_dir   = max(t_cross, t_near) * w_sky
            out_dir = (1.0 - t_dir) * dir_g + t_dir * dir_s
            n_od = float(np.linalg.norm(out_dir))
            out_dir = (out_dir / n_od) if n_od > 1e-6 else dir_s
            mag_same  = min(0.10, excess)
            mag_cross = min(0.12, excess + d_g)
            t_mag     = t_cross * w_sky
            push_mag  = (mag_same + t_mag * (mag_cross - mag_same)) * w_on
        else:
            out_dir  = dir_s
            push_mag = min(0.12, excess + d_g) * w_on
    else:
        out_dir  = (v_g / n_g) if n_g > 1e-4 else np.array([0.0, 0.0, 1.0], dtype=np.float64)
        push_mag = min(0.10, excess) * w_on
    if push_mag <= 1e-5:
        return None, 0.0
    return out_dir, push_mag

def solve_two_bone_arm_ik(pSh, pEl, pHa, pTgt, L1, L2, weight, pole_override=None):
    if weight <= 1e-4 or L1 < 1e-4 or L2 < 1e-4:
        return pEl.copy(), pHa.copy(), ID_Q.copy(), ID_Q.copy()
    tBlend = pHa + weight * (pTgt - pHa)
    toT = tBlend - pSh
    dist = float(np.linalg.norm(toT))
    if dist < 1e-5:
        return pEl.copy(), pHa.copy(), ID_Q.copy(), ID_Q.copy()
    maxR = (L1 + L2) * 0.985
    minR = min(maxR * 0.5, abs(L1 - L2) + 0.04)
    if dist > maxR:
        toT = toT * (maxR / dist); dist = maxR
    elif dist < minR:
        toT = toT * (minR / dist); dist = minR
    dirT = toT / dist
    cosA = min(1.0, max(-1.0, (L1*L1 + dist*dist - L2*L2) / (2.0 * L1 * dist)))
    sinA = math.sqrt(max(0.0, 1.0 - cosA*cosA))

    fkU = pEl - pSh
    fkF = pHa - pEl
    fkH = pHa - pSh
    fkHLen = float(np.linalg.norm(fkH))

    if pole_override is not None:
        pole = pole_override.copy()
    else:
        poleFk = np.array([0.0, -1.0, 0.0], dtype=np.float64)
        fkHDir = np.zeros(3, dtype=np.float64)
        if fkHLen > 1e-5:
            fkHDir = fkH / fkHLen
            poleFk = fkU - float(np.dot(fkU, fkHDir)) * fkHDir
        if float(np.linalg.norm(poleFk)) > 1e-4 and fkHLen > 1e-5:
            pole = qrot(shortest_arc(fkHDir, dirT), poleFk)
        else:
            pole = np.array([0.0, -1.0, -0.3], dtype=np.float64)

    pole = pole - float(np.dot(pole, dirT)) * dirT
    nPole = float(np.linalg.norm(pole))
    if nPole < 1e-6:
        fb = np.array([0.0, -1.0 if abs(dirT[1]) < 0.9 else 0.0, 0.0 if abs(dirT[1]) < 0.9 else -1.0])
        pole = fb - float(np.dot(fb, dirT)) * dirT
        nPole = float(np.linalg.norm(pole))
        if nPole < 1e-6:
            return pEl.copy(), pHa.copy(), ID_Q.copy(), ID_Q.copy()
    pole /= nPole

    newUDir = cosA * dirT + sinA * pole
    outEl = pSh + L1 * newUDir
    outHa = pSh + toT
    newFDir = outHa - outEl
    nf = float(np.linalg.norm(newFDir))
    if nf < 1e-6:
        return pEl.copy(), pHa.copy(), ID_Q.copy(), ID_Q.copy()
    newFDir /= nf
    outQDu = shortest_arc(fkU, newUDir)
    fkFAfterU = qrot(outQDu, fkF)
    qDfRel = shortest_arc(fkFAfterU, newFDir)
    outQDf = qnorm(qmul(qDfRel, outQDu))
    return outEl, outHa, outQDu, outQDf

def solve_actor_contact_ik_c4(rigs, oas, fi, entity_scales, actor_scales, scene_scale, sky_poses, gta_fk_poses):
    """Exact 1:1 port of Config C4 solveActorContactIK in src/skeleton_engine.h."""
    n = len(rigs)
    if n < 2:
        return gta_fk_poses, [{} for _ in range(n)]

    ik_deltas_per_actor = [{} for _ in range(n)]
    for actorIdx in range(n):
        actorMap = [actorIdx]
        if n <= 3:
            for i in range(n):
                if i != actorIdx:
                    actorMap.append(i)
        else:
            dists = sorted((float(np.sum((gta_fk_poses[i][0] - gta_fk_poses[actorIdx][0])**2)), i)
                           for i in range(n) if i != actorIdx)
            actorMap.extend([i for _, i in dists[:2]])
        localCount = len(actorMap)

        skyLocal    = [sky_poses[actorMap[li]] for li in range(localCount)]
        gtaLocal    = [gta_fk_poses[actorMap[li]] for li in range(localCount)]
        bodyScLocal = [scene_scale * actor_scales[actorMap[li]] for li in range(localCount)]

        cands    = [[[] for _ in range(2)] for _ in range(localCount)]
        domIsArm = [[False, False] for _ in range(localCount)]

        def detect(ai):
            for side in (0, 1):
                pWrist = skyLocal[ai][SLOT_L_HAND if side == 0 else SLOT_R_HAND]
                pPalm  = skyLocal[ai][CJOINT_L_PALM if side == 0 else CJOINT_R_PALM]
                arr = []; bestSc = 1e9; bestArm = False
                for bi in range(localCount):
                    if bi == ai:
                        continue
                    for si, (_, jA, jB, rFl, isArm, _) in enumerate(K_PARTNER_SEGS):
                        sA = skyLocal[bi][jA]; sB = skyLocal[bi][jB]
                        cpP, tP = closest_point_on_segment(pPalm, sA, sB)
                        cpW, tW = closest_point_on_segment(pWrist, sA, sB)
                        dp = float(np.linalg.norm(pPalm - cpP))
                        dw = float(np.linalg.norm(pWrist - cpW))
                        if dw < dp:
                            dUse, tUse, cpUse = dw, tW, cpW
                        else:
                            dUse, tUse, cpUse = dp, tP, cpP
                        clr = dUse - rFl
                        w   = 1.0 - smoothstep(0.045, 0.140, clr)
                        sc  = max(0.0, clr) + 0.50 * dUse
                        if sc < bestSc:
                            bestSc = sc; bestArm = isArm
                        if w > 1e-4:
                            arr.append({"bi": bi, "si": si, "isArm": isArm, "t": tUse,
                                        "score": sc, "w": w, "pOff": pPalm - cpUse})
                # Fix #6 (self-touch target): own-body segments for Actor 0 (never updates domIsArm).
                if ENABLE_SELF_TARGET and ai == 0:
                    for si in SELF_SEG_IDX:
                        _, jA, jB, rFl, _, _ = K_PARTNER_SEGS[si]
                        sA = skyLocal[ai][jA]; sB = skyLocal[ai][jB]
                        cpP, tP = closest_point_on_segment(pPalm, sA, sB)
                        cpW, tW = closest_point_on_segment(pWrist, sA, sB)
                        dp = float(np.linalg.norm(pPalm - cpP))
                        dw = float(np.linalg.norm(pWrist - cpW))
                        if dw < dp:
                            dUse, tUse, cpUse = dw, tW, cpW
                        else:
                            dUse, tUse, cpUse = dp, tP, cpP
                        clr = dUse - rFl
                        w   = 1.0 - smoothstep(0.045, 0.140, clr)
                        sc  = max(0.0, clr) + 0.50 * dUse
                        if w > 1e-4:
                            arr.append({"bi": ai, "si": si, "isArm": False, "t": tUse,
                                        "score": sc, "w": w, "pOff": pPalm - cpUse})
                arr.sort(key=lambda x: x["score"])
                cands[ai][side] = arr[:4]
                domIsArm[ai][side] = bestArm if arr else False

        detect(0)
        any_partner_near = any(
            float(np.sum(((skyLocal[li][0] - skyLocal[0][0]) * scene_scale) ** 2)) <= 2.25
            for li in range(1, localCount)
        )
        has_my_contact = bool(cands[0][0] or cands[0][1])
        if not any_partner_near and not has_my_contact:
            continue
        if has_my_contact:
            for li in range(1, localCount):
                detect(li)

        ikHand  = [[gtaLocal[li][SLOT_L_HAND].copy(),    gtaLocal[li][SLOT_R_HAND].copy()]    for li in range(localCount)]
        ikElbow = [[gtaLocal[li][SLOT_L_FOREARM].copy(), gtaLocal[li][SLOT_R_FOREARM].copy()] for li in range(localCount)]
        ikPalm  = [[gtaLocal[li][CJOINT_L_PALM].copy(),  gtaLocal[li][CJOINT_R_PALM].copy()]  for li in range(localCount)]

        qClav = [ID_Q.copy(), ID_Q.copy()]
        qUArm = [ID_Q.copy(), ID_Q.copy()]
        qFArm = [ID_Q.copy(), ID_Q.copy()]
        shUsed      = [gtaLocal[0][SLOT_L_UPPERARM].copy(), gtaLocal[0][SLOT_R_UPPERARM].copy()]
        elFkShifted = [gtaLocal[0][SLOT_L_FOREARM].copy(),  gtaLocal[0][SLOT_R_FOREARM].copy()]
        haFkShifted = [gtaLocal[0][SLOT_L_HAND].copy(),     gtaLocal[0][SLOT_R_HAND].copy()]

        if has_my_contact:
            def curPos(ai, j):
                if j == SLOT_L_HAND:    return ikHand[ai][0]
                if j == SLOT_R_HAND:    return ikHand[ai][1]
                if j == SLOT_L_FOREARM: return ikElbow[ai][0]
                if j == SLOT_R_FOREARM: return ikElbow[ai][1]
                if j == CJOINT_L_PALM:  return ikPalm[ai][0]
                if j == CJOINT_R_PALM:  return ikPalm[ai][1]
                return gtaLocal[ai][j]

            mutual = [[(-1, -1), (-1, -1)] for _ in range(localCount)]
            for ai in range(localCount):
                for side in (0, 1):
                    if not cands[ai][side]:
                        continue
                    found = False
                    for bi in range(localCount):
                        if bi == ai or found:
                            continue
                        for ps in (0, 1):
                            wMe = max((c["w"] for c in cands[ai][side]
                                       if c["bi"] == bi and K_PARTNER_SEGS[c["si"]][4] and K_PARTNER_SEGS[c["si"]][5] == ps),
                                      default=0.0)
                            if wMe <= 0.3:
                                continue
                            wPt = max((c["w"] for c in cands[bi][ps]
                                       if c["bi"] == ai and K_PARTNER_SEGS[c["si"]][4] and K_PARTNER_SEGS[c["si"]][5] == side),
                                      default=0.0)
                            if wPt > 0.3:
                                mutual[ai][side] = (bi, ps); found = True; break

            def compute_target(ai, side, mutBi, mutPs):
                arr = cands[ai][side]
                if not arr:
                    return None
                pMyPalmFk  = gtaLocal[ai][CJOINT_L_PALM if side == 0 else CJOINT_R_PALM]
                pMyWristFk = gtaLocal[ai][SLOT_L_HAND   if side == 0 else SLOT_R_HAND]
                gtaPalmOff = pMyPalmFk - pMyWristFk
                minSc = min(c["score"] for c in arr)
                invTau = 1.0 / 0.008
                num = np.zeros(3); den = 0.0; wMax = 0.0
                for c in arr:
                    _, jA, jB, _, isArm, armSide = K_PARTNER_SEGS[c["si"]]
                    alpha = c["w"] * math.exp(-(c["score"] - minSc) * invTau)
                    if mutBi >= 0 and c["bi"] == mutBi and isArm and armSide == mutPs:
                        pPtPalmFk = gtaLocal[mutBi][CJOINT_L_PALM if mutPs == 0 else CJOINT_R_PALM]
                        skyPA = skyLocal[ai][CJOINT_L_PALM if side == 0 else CJOINT_R_PALM]
                        skyPB = skyLocal[mutBi][CJOINT_L_PALM if mutPs == 0 else CJOINT_R_PALM]
                        desPalm = 0.5 * (pMyPalmFk + pPtPalmFk) + 0.5 * (skyPA - skyPB) * scene_scale
                    else:
                        gA = curPos(c["bi"], jA); gB = curPos(c["bi"], jB)
                        gCp = (1.0 - c["t"]) * gA + c["t"] * gB
                        desPalm = gCp + c["pOff"] * scene_scale
                    num += alpha * (desPalm - gtaPalmOff)
                    den += alpha
                    wMax = max(wMax, c["w"])
                if den < 1e-8 or wMax < 1e-4:
                    return None
                return num / den, wMax

            def solve_one(ai, side, tgt, w):
                gi = actorMap[ai]
                S = entity_scales[gi]; rig = rigs[gi]
                pCl = gtaLocal[ai][SLOT_L_CLAVICLE if side == 0 else SLOT_R_CLAVICLE].copy()
                pSh = gtaLocal[ai][SLOT_L_UPPERARM if side == 0 else SLOT_R_UPPERARM].copy()
                pEl = gtaLocal[ai][SLOT_L_FOREARM  if side == 0 else SLOT_R_FOREARM].copy()
                pHa = gtaLocal[ai][SLOT_L_HAND     if side == 0 else SLOT_R_HAND].copy()
                L1, L2 = (rig.armLenL if side == 0 else rig.armLenR)
                L1 *= S; L2 *= S

                qDc = ID_Q.copy()
                tBlend = pHa + w * (tgt - pHa)
                dRaw = float(np.linalg.norm(tBlend - pSh))
                kClavRad = math.radians(8.0)
                if dRaw > 0.88 * (L1 + L2):
                    needFrac = smoothstep(0.88 * (L1 + L2), 1.05 * (L1 + L2), dRaw)
                    vClSh = pSh - pCl; vClT = tBlend - pCl
                    qFull = shortest_arc(vClSh, vClT)
                    ang = 2.0 * math.acos(min(1.0, max(0.0, abs(float(qFull[3])))))
                    if ang > 1e-4:
                        tCl = min(1.0, (kClavRad * needFrac) / ang)
                        qDc = qslerp(ID_Q, qFull, tCl)
                        newSh = pCl + qrot(qDc, vClSh)
                        shShift = newSh - pSh
                        pSh = newSh; pEl = pEl + shShift; pHa = pHa + shShift

                nEl, nHa, qDu, qDf = solve_two_bone_arm_ik(pSh, pEl, pHa, tgt, L1, L2, w)
                fkPalm  = gtaLocal[ai][CJOINT_L_PALM if side == 0 else CJOINT_R_PALM]
                fkWrist = gtaLocal[ai][SLOT_L_HAND   if side == 0 else SLOT_R_HAND]
                ikElbow[ai][side] = nEl; ikHand[ai][side] = nHa; ikPalm[ai][side] = nHa + (fkPalm - fkWrist)
                if ai == 0:
                    qClav[side] = qDc; qUArm[side] = qDu; qFArm[side] = qDf
                    shUsed[side] = pSh.copy(); elFkShifted[side] = pEl.copy(); haFkShifted[side] = pHa.copy()

            p1 = {}
            for ai in range(localCount):
                for side in (0, 1):
                    if not cands[ai][side]:
                        continue
                    mBi, mPs = mutual[ai][side]
                    if mBi >= 0:
                        res = compute_target(ai, side, mBi, mPs)
                        if res: p1[(ai, side)] = res
                    elif not domIsArm[ai][side]:
                        res = compute_target(ai, side, -1, -1)
                        if res: p1[(ai, side)] = res
            for (ai, side), (tgt, w) in p1.items():
                solve_one(ai, side, tgt, w)
            for ai in range(localCount):
                for side in (0, 1):
                    arr = cands[ai][side]
                    if not arr or mutual[ai][side][0] >= 0:
                        continue
                    anyArm = ((ai, side) not in p1) or any(c["isArm"] for c in arr)
                    if anyArm:
                        res = compute_target(ai, side, -1, -1)
                        if res: solve_one(ai, side, res[0], res[1])

        # Fix #4: C1-smooth Excess-Penetration Arm Capsule Avoidance (Forearm + Hand vs 7 partner capsules)
        rig0 = rigs[actorIdx]; S0 = entity_scales[actorIdx]; scA = bodyScLocal[0]
        partner_caps_gta = []
        partner_caps_sky = []
        for bi in range(1, localCount):
            scB = bodyScLocal[bi]
            for c_g, c_s in zip(build_eval_capsules(gtaLocal[bi], scB)[:7],
                                build_eval_capsules(skyLocal[bi] * scene_scale, scB)[:7]):
                partner_caps_gta.append((c_g[1], c_g[2], c_g[3]))
                partner_caps_sky.append((c_s[1], c_s[2], c_s[3]))

        # Fix #5 (self-touch): add own Pelvis + L/R Thigh capsules (indices 0,5,6; excludes arms)
        if ENABLE_SELF_CAPS:
            self_g = build_eval_capsules(gtaLocal[0], scA)
            self_s = build_eval_capsules(skyLocal[0] * scene_scale, scA)
            for idx in (0, 5, 6):
                partner_caps_gta.append((self_g[idx][1], self_g[idx][2], self_g[idx][3]))
                partner_caps_sky.append((self_s[idx][1], self_s[idx][2], self_s[idx][3]))

        rFA = 0.040 * scA
        rHa = 0.032 * scA
        for side in (0, 1):
            jEl = SLOT_L_FOREARM if side == 0 else SLOT_R_FOREARM
            jHa = SLOT_L_HAND    if side == 0 else SLOT_R_HAND
            jPa = CJOINT_L_PALM  if side == 0 else CJOINT_R_PALM
            L1, L2 = (rig0.armLenL if side == 0 else rig0.armLenR)
            L1 *= S0; L2 *= S0

            pSh     = shUsed[side].copy()
            curEl   = ikElbow[0][side].copy()
            curHa   = ikHand[0][side].copy()
            palmOff = gtaLocal[0][jPa] - gtaLocal[0][jHa]
            skyEl   = skyLocal[0][jEl] * scene_scale
            skyHa   = skyLocal[0][jHa] * scene_scale
            skyPa   = skyLocal[0][jPa] * scene_scale

            for _it in range(2):
                push_ha = np.zeros(3)
                push_el = np.zeros(3)
                curPa   = curHa + palmOff

                for (gA, gB, rB), (sA, sB, _) in zip(partner_caps_gta, partner_caps_sky):
                    # 1) Forearm [curEl -> curHa]
                    d_g, s_g, _, c1_g, c2_g = seg_seg_closest(curEl, curHa, gA, gB)
                    pen_g = (rFA + rB) - d_g
                    if pen_g > 0.002:
                        d_s, _, _, c1_s, c2_s = seg_seg_closest(skyEl, skyHa, sA, sB)
                        ex = pen_g - max(0.0, (rFA + rB) - d_s)
                        if ex > 0.002:
                            od, mg = compute_capsule_avoid_push(c1_g, c2_g, d_g, c1_s, c2_s, ex)
                            if od is not None:
                                w_el = 1.0 - s_g; w_ha = s_g
                                nw = max(0.5, w_el * w_el + w_ha * w_ha)
                                push_el += od * (mg * w_el / nw)
                                push_ha += od * (mg * w_ha / nw)

                    # 2) Hand [curHa -> curPa]
                    d_g, _, _, c1_g, c2_g = seg_seg_closest(curHa, curPa, gA, gB)
                    pen_g = (rHa + rB) - d_g
                    if pen_g > 0.002:
                        d_s, _, _, c1_s, c2_s = seg_seg_closest(skyHa, skyPa, sA, sB)
                        ex = pen_g - max(0.0, (rHa + rB) - d_s)
                        if ex > 0.002:
                            od, mg = compute_capsule_avoid_push(c1_g, c2_g, d_g, c1_s, c2_s, ex)
                            if od is not None:
                                push_ha += od * mg

                nh = float(np.linalg.norm(push_ha))
                ne = float(np.linalg.norm(push_el))
                if nh < 0.0005 and ne < 0.0005:
                    break
                if nh > 0.12:
                    push_ha *= (0.12 / nh)
                if ne > 0.12:
                    push_el *= (0.12 / ne)

                new_tgt_ha = curHa + push_ha
                pole_vec   = (curEl + push_el) - pSh
                curEl, curHa, qDu_new, qDf_new = solve_two_bone_arm_ik(
                    pSh, elFkShifted[side], haFkShifted[side], new_tgt_ha, L1, L2, 1.0, pole_override=pole_vec
                )
                qUArm[side] = qDu_new; qFArm[side] = qDf_new
                ikElbow[0][side] = curEl; ikHand[0][side] = curHa; ikPalm[0][side] = curHa + palmOff

        ik_deltas_per_actor[actorIdx] = {
            SLOT_L_CLAVICLE: qClav[0], SLOT_L_UPPERARM: qUArm[0], SLOT_L_FOREARM: qFArm[0],
            SLOT_R_CLAVICLE: qClav[1], SLOT_R_UPPERARM: qUArm[1], SLOT_R_FOREARM: qFArm[1],
        }

    gta_ik_poses = [
        eval_gta_contact_fk(rigs[i], oas[i], fi, entity_scales[i], actor_scales[i], scene_scale, ik_deltas_per_actor[i])
        for i in range(n)
    ]
    return gta_ik_poses, ik_deltas_per_actor

# ============================================================================
#  Multiprocessing Worker State & Per-Scene Audit
# ============================================================================
_G_RIG_M = None
_G_RIG_F = None
_G_ANIM_DIR = None
_G_SAMPLE_FRAMES = 4

def _init_worker(gta_json, anim_dir, sample_frames):
    global _G_RIG_M, _G_RIG_F, _G_ANIM_DIR, _G_SAMPLE_FRAMES
    _G_RIG_M = GTAC4Rig(gta_json, leg_scale=1.000, torso_scale=1.000, s_own=1.027, name="Male")
    _G_RIG_F = GTAC4Rig(gta_json, leg_scale=0.916, torso_scale=0.916, s_own=0.942, name="Female")
    _G_ANIM_DIR = anim_dir
    _G_SAMPLE_FRAMES = sample_frames

def _audit_one_scene(args):
    scene_path, pack_name = args
    sname = os.path.splitext(os.path.basename(scene_path))[0]
    try:
        with open(scene_path, "r", encoding="utf-8") as f:
            sc = json.load(f)
    except Exception as ex:
        return {"scene": sname, "pack": pack_name, "error": f"json_error: {ex}"}

    actors_def = sc.get("actors", [])
    speeds = sc.get("speeds", [])
    if not actors_def or not speeds:
        return {"scene": sname, "pack": pack_name, "skipped": True}

    base_anim = speeds[0].get("animation", "")
    oas = []
    missing = []
    for idx, ad in enumerate(actors_def):
        ai_idx = ad.get("animationIndex", idx)
        if ai_idx is None:
            ai_idx = idx
        fname = f"{base_anim}_{ai_idx}.oanim".lower()
        oa = load_oanim(os.path.join(_G_ANIM_DIR, fname))
        if oa is None:
            missing.append(fname)
        else:
            oas.append(oa)
    if missing:
        return {"scene": sname, "pack": pack_name, "missing_oanim": missing}

    n_act = len(actors_def)
    rigs = [
        _G_RIG_M if (str(a.get("intendedSex", "")).lower() == "male" or
                     (str(a.get("intendedSex", "")) == "" and i == 0))
        else _G_RIG_F
        for i, a in enumerate(actors_def)
    ]
    a_scales = [float(a.get("scale", 1.0)) for a in actors_def]
    entity_scales, sScene, scene_scale, _ = compute_deployed_scales(rigs, a_scales, auto_scale=True)
    body_scales = [scene_scale * sScene[i] for i in range(n_act)]

    nf = min(oa["nFrames"] for oa in oas)
    n_samp = min(_G_SAMPLE_FRAMES, nf)
    frames = sorted(set(int(round(k * (nf - 1) / max(1, n_samp - 1))) for k in range(n_samp)))

    furn = str(sc.get("furniture", "")).lower()
    is_ground = furn in ("", "none", "ground")
    is_true_kiss = ("kiss" in sname.lower()) and ("foot" not in sname.lower()) and (n_act == 2)

    sc_arm_ex = 0.0
    sc_all_ex = 0.0
    sc_best_pair = "-"
    sc_raw_sky = 0.0
    sc_raw_ik  = 0.0
    gnd_clip = False
    worst_gnd_z = 0.0
    wrist_anom = 0

    sh_errs, el_errs, ha_ik_errs, hd_errs = [], [], [], []
    kiss_z, kiss_3d = [], []

    for fi in frames:
        sky_raw = [reconstruct_skyrim_pose(oas[i], fi, sScene[i]) for i in range(n_act)]
        sky_sc  = [p * scene_scale for p in sky_raw]
        gta_fk  = [eval_gta_contact_fk(rigs[i], oas[i], fi, entity_scales[i], sScene[i], scene_scale) for i in range(n_act)]
        gta_ik, _ = solve_actor_contact_ik_c4(rigs, oas, fi, entity_scales, sScene, scene_scale, sky_raw, gta_fk)

        if is_ground:
            for i in range(n_act):
                for j in (SLOT_PELVIS, SLOT_HEAD, SLOT_L_FOREARM, SLOT_R_FOREARM, SLOT_L_HAND, SLOT_R_HAND):
                    sz, gz = sky_sc[i][j][2], gta_ik[i][j][2]
                    if gz < -0.025 and (sz - gz) > 0.020:
                        gnd_clip = True
                        worst_gnd_z = min(worst_gnd_z, gz * 100.0)

        for i in range(n_act):
            hd_errs.append(float(np.linalg.norm(gta_ik[i][SLOT_HEAD] - sky_sc[i][SLOT_HEAD])) * 100.0)
            for side in (0, 1):
                jSh = SLOT_L_UPPERARM if side == 0 else SLOT_R_UPPERARM
                jEl = SLOT_L_FOREARM  if side == 0 else SLOT_R_FOREARM
                jHa = SLOT_L_HAND     if side == 0 else SLOT_R_HAND
                jPa = CJOINT_L_PALM   if side == 0 else CJOINT_R_PALM
                sh_errs.append(float(np.linalg.norm(gta_fk[i][jSh] - sky_sc[i][jSh])) * 100.0)
                el_errs.append(float(np.linalg.norm(gta_ik[i][jEl] - sky_sc[i][jEl])) * 100.0)
                ha_ik_errs.append(float(np.linalg.norm(gta_ik[i][jHa] - sky_sc[i][jHa])) * 100.0)
                wr  = vec_angle_deg(gta_ik[i][jHa] - gta_ik[i][jEl], gta_ik[i][jPa] - gta_ik[i][jHa])
                swr = vec_angle_deg(sky_sc[i][jHa] - sky_sc[i][jEl], sky_sc[i][jPa] - sky_sc[i][jHa])
                if wr > 95.0 and (wr - swr) > 25.0:
                    wrist_anom += 1

        if is_true_kiss:
            qH0 = oas[0]["qdelta"][fi, SLOT_HEAD] if oas[0]["has_slot"][SLOT_HEAD] else oas[0]["rrot"][fi]
            qH1 = oas[1]["qdelta"][fi, SLOT_HEAD] if oas[1]["has_slot"][SLOT_HEAD] else oas[1]["rrot"][fi]
            gm0 = gta_ik[0][SLOT_HEAD] + qrot(qH0, rigs[0].headToMouthChar * entity_scales[0])
            gm1 = gta_ik[1][SLOT_HEAD] + qrot(qH1, rigs[1].headToMouthChar * entity_scales[1])
            sm0 = sky_sc[0][SLOT_HEAD] + qrot(qH0, np.array([0.0, 0.0, -0.05 * sScene[0] * scene_scale]))
            sm1 = sky_sc[1][SLOT_HEAD] + qrot(qH1, np.array([0.0, 0.0, -0.05 * sScene[1] * scene_scale]))
            dm  = (gm0 - gm1) - (sm0 - sm1)
            kiss_z.append(abs(dm[2]) * 100.0)
            kiss_3d.append(float(np.linalg.norm(dm)) * 100.0)

        if n_act >= 2:
            caps_sky = [build_eval_capsules(sky_sc[i], body_scales[i]) for i in range(n_act)]
            caps_ik  = [build_eval_capsules(gta_ik[i], body_scales[i]) for i in range(n_act)]
            for ai in range(n_act):
                scA = body_scales[ai]
                for bi in range(n_act):
                    if ai == bi:
                        continue
                    for p_idx, (p_name, pjA, pjB, p_r) in enumerate(PROBE_SEGS):
                        is_arm = (p_idx < 6)
                        rA = p_r * scA
                        for ci in range(len(caps_sky[bi])):
                            b_name = caps_sky[bi][ci][0]
                            rsum = rA + caps_sky[bi][ci][3]
                            ds = seg_seg_closest(sky_sc[ai][pjA], sky_sc[ai][pjB], caps_sky[bi][ci][1], caps_sky[bi][ci][2])[0]
                            di = seg_seg_closest(gta_ik[ai][pjA], gta_ik[ai][pjB], caps_ik[bi][ci][1],  caps_ik[bi][ci][2])[0]
                            ps = max(0.0, (rsum - ds) * 100.0)
                            pi = max(0.0, (rsum - di) * 100.0)
                            ex = max(0.0, pi - ps)
                            if ex > sc_all_ex:
                                sc_all_ex = ex
                            if is_arm and ex > sc_arm_ex:
                                sc_arm_ex = ex
                                sc_best_pair = f"A{ai}.{p_name}->A{bi}.{b_name}"
                                sc_raw_sky = ps
                                sc_raw_ik  = pi

    return {
        "scene": sname, "pack": pack_name, "n_act": n_act,
        "arm_ex": sc_arm_ex, "all_ex": sc_all_ex, "best_pair": sc_best_pair,
        "raw_sky": sc_raw_sky, "raw_ik": sc_raw_ik,
        "sh_mean": float(np.mean(sh_errs)) if sh_errs else 0.0,
        "el_mean": float(np.mean(el_errs)) if el_errs else 0.0,
        "ha_ik_mean": float(np.mean(ha_ik_errs)) if ha_ik_errs else 0.0,
        "hd_mean": float(np.mean(hd_errs)) if hd_errs else 0.0,
        "kiss_z": kiss_z, "kiss_3d": kiss_3d,
        "gnd_clip": gnd_clip, "worst_gnd_z": worst_gnd_z,
        "wrist_anom": wrist_anom,
    }

def discover_skeleton_dump(explicit_path):
    if explicit_path:
        return explicit_path
    candidates = [
        os.path.join(os.environ.get("LOCALAPPDATA", ""), "VODKA", "mods", "OStimGTA_skeleton_dump.json"),
        r"C:\Users\imperator\AppData\Local\VODKA\mods\OStimGTA_skeleton_dump.json",
    ]
    for p in candidates:
        if p and os.path.isfile(p):
            return p
    return candidates[0]

def infer_pack_name(scene_path, scenes_root):
    rel = os.path.relpath(scene_path, scenes_root)
    parts = rel.replace("\\", "/").split("/")
    return parts[0] if len(parts) > 1 else "root"

# ============================================================================
#  Source Audit (--source-only): reconstructed Skyrim pose vs true HKX FK
# ============================================================================
K_SOURCE_JOINT_NAMES = [
    "Pelvis", "Spine0", "Spine1", "Spine2", "Neck", "Head",
    "L_Clavicle", "L_UpperArm", "L_Forearm", "L_Hand",
    "R_Clavicle", "R_UpperArm", "R_Forearm", "R_Hand",
    "L_Thigh", "L_Calf", "L_Foot", "L_Toe0",
    "R_Thigh", "R_Calf", "R_Foot", "R_Toe0",
]

def index_source_hkx(ref_dir):
    by_name = defaultdict(list)
    for root, dirs, files in os.walk(ref_dir):
        dirs[:] = [d for d in dirs if d != "_zips"]
        for fn in files:
            if fn.lower().endswith(".hkx"):
                p = os.path.join(root, fn)
                by_name[fn.lower()].append((p, os.path.getsize(p)))
    return by_name

def find_source_hkx(by_name, entry):
    """Resolve a manifest entry: same size, preferring the path that ends with sourceRel."""
    rel = str(entry.get("sourceRel", "")).replace("\\", "/").lower()
    same_size = [p for p, sz in by_name.get(rel.rsplit("/", 1)[-1], []) if sz == entry.get("srcSize")]
    exact = [p for p in same_size if p.replace("\\", "/").lower().endswith("/" + rel)]
    return (exact or same_size or [None])[0]

def _source_check_one(args):
    """Worker: (frames, 22) joint position error in cm (NaN where the source has no such bone)."""
    name, pack, oanim_path, hkx_path, n_samples = args
    oa = load_oanim(oanim_path)
    if oa is None:
        return name, pack, None, None, "unreadable .oanim"
    try:
        import convert_ostim as co
        import inspect_hkx as ih
        info = ih.parse_hkx(hkx_path)
        slot_tracks, parents, topo, _ = co.resolve_fk_and_slots(info)
        nf = oa["nFrames"]
        frames = np.unique(np.linspace(0, nf - 1, min(n_samples, nf)).round().astype(int))
        times = np.linspace(0.0, float(info.duration), nf)[frames] if nf > 1 else np.zeros(1)
        lp, lr = co.sample_tracks_batch(info, times, topo)
        wp, _ = co.run_fk_batch(lp, lr, topo, parents)
        err = np.full((len(frames), 22), np.nan)
        for i, fi in enumerate(frames):
            rec = reconstruct_skyrim_pose(oa, int(fi), 1.0)
            for slot, track in slot_tracks:
                if slot < 22:
                    err[i, slot] = 100.0 * np.linalg.norm(wp[track][i] * co.SKYRIM_TO_METERS - rec[slot])
        return name, pack, oa["version"], err, None
    except Exception as ex:
        return name, pack, oa["version"], None, f"{type(ex).__name__}: {ex}"

def _err_stats(err):
    """(22, 3) mean / p90 / max per joint."""
    return np.stack([np.nanmean(err, axis=0), np.nanpercentile(err, 90, axis=0), np.nanmax(err, axis=0)], axis=1)

def run_source_audit(args, anim_dir):
    t0 = time.time()
    manifest_path = os.path.join(anim_dir, "manifest.json")
    for p, what in ((manifest_path, "Animation manifest"), (args.ref_dir, "Source pack directory (--ref-dir)")):
        if not os.path.exists(p):
            print(f"[ERROR] {what} not found: {p}", file=sys.stderr)
            return 2
    with open(manifest_path, "r", encoding="utf-8") as f:
        anims = json.load(f)["animations"]
    filt = args.pack.strip().lower()
    per_pack = defaultdict(list)
    for name, e in sorted(anims.items()):
        if "aliasOf" in e or (filt and filt not in str(e.get("pack", "")).lower() and filt not in name):
            continue
        per_pack[e.get("pack", "?")].append((name, e))

    by_name = index_source_hkx(args.ref_dir)
    tasks, failed = [], []
    for pack, entries in sorted(per_pack.items()):
        if 0 < args.clips_per_pack < len(entries):
            pick = np.linspace(0, len(entries) - 1, args.clips_per_pack).round().astype(int)
            entries = [entries[i] for i in pick]
        for name, e in entries:
            hkx = find_source_hkx(by_name, e)
            if hkx is None:
                failed.append((name, pack, "source .hkx not found"))
            else:
                tasks.append((name, pack, os.path.join(anim_dir, name + ".oanim"), hkx, args.sample_frames))
    if not tasks:
        print("[ERROR] No clips to compare (check --pack / --ref-dir)", file=sys.stderr)
        return 2

    if args.workers <= 1 or len(tasks) < 8:
        results = [_source_check_one(t) for t in tasks]
    else:
        with ProcessPoolExecutor(max_workers=args.workers) as ex:
            results = list(ex.map(_source_check_one, tasks, chunksize=max(1, len(tasks) // (args.workers * 8))))

    pack_err, versions, clip_max = defaultdict(list), defaultdict(int), []
    for name, pack, ver, err, why in results:
        if why:
            failed.append((name, pack, why))
            continue
        versions[ver] += 1
        pack_err[pack].append(err)
        j = int(np.nanargmax(np.nanmax(err, axis=0)))
        clip_max.append((float(np.nanmax(err[:, j])), name, pack, K_SOURCE_JOINT_NAMES[j]))

    n_ok = sum(len(v) for v in pack_err.values())
    print(f"OSTIMGTA SOURCE AUDIT (.oanim reconstruction vs HKX FK)  |  {n_ok} clips in {time.time() - t0:.1f}s")
    print(f"  Clips by .oanim version: {dict(sorted(versions.items()))}  |  Failed: {len(failed)}")
    print("  Joint position error in cm at Skyrim scale 1.0: mean / p90 / max")
    stats = {p: _err_stats(np.concatenate(v)) for p, v in sorted(pack_err.items())}
    if len(stats) > 1:
        stats["ALL"] = _err_stats(np.concatenate([e for v in pack_err.values() for e in v]))
    packs = list(stats)
    for c0 in range(0, len(packs), 6):
        cols = packs[c0:c0 + 6]
        print("\n  " + f"{'Joint':11s}" + "".join(f" | {p[:17]:>17s}" for p in cols))
        for j, jn in enumerate(K_SOURCE_JOINT_NAMES):
            print("  " + f"{jn:11s}" + "".join(" | {:5.2f} {:5.2f} {:5.2f}".format(*stats[p][j]) for p in cols))
    clip_max.sort(reverse=True)
    if args.top > 0 and clip_max:
        print("\n  WORST CLIPS (largest single-joint error)")
        for v, name, pack, jn in clip_max[:args.top]:
            print(f"    {v:6.2f} cm  {jn:11s} {name} [{pack}]")
    for name, pack, why in failed[:10]:
        print(f"    [FAILED] {name} [{pack}]: {why}")

    failures = [f"{len(failed)} clip(s) could not be compared"] if failed else []
    if stats:
        worst_p90 = float(np.nanmax(stats[packs[-1]][:, 1]))
        if worst_p90 > args.max_source_p90:
            failures.append(f"Worst joint P90 error: {worst_p90:.2f} cm > {args.max_source_p90:.2f} cm")
    print("\nSOURCE AUDIT VERDICT: " + ("[FAIL] " + "; ".join(failures) if failures else "[PASS]"))
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump({
                "verdict": "FAIL" if failures else "PASS", "failures": failures, "clips": n_ok,
                "versions": {str(k): v for k, v in versions.items()},
                "failed": [{"clip": n, "pack": p, "reason": w} for n, p, w in failed],
                "joint_err_cm": {p: {jn: dict(zip(("mean", "p90", "max"), map(float, s[j])))
                                     for j, jn in enumerate(K_SOURCE_JOINT_NAMES)} for p, s in stats.items()},
            }, f, indent=2)
    return 1 if failures else 0

def main():
    parser = argparse.ArgumentParser(description="OStimGTA Offline Animation QA & Clipping Audit (Config C4)")
    parser.add_argument("--dist-dir", default=os.path.join(os.path.dirname(__file__), "..", "dist", "OStimGTA"),
                        help="Path to dist/OStimGTA directory containing data/scenes and animations/")
    parser.add_argument("--skeleton-dump", default=None,
                        help="Path to OStimGTA_skeleton_dump.json (auto-discovered if omitted)")
    parser.add_argument("--sample-frames", type=int, default=4,
                        help="Number of evenly-spaced frames sampled per scene (default: 4)")
    parser.add_argument("--workers", type=int, default=max(1, min(8, os.cpu_count() or 1)),
                        help="Worker process count (default: min(8, cpu_count))")
    parser.add_argument("--pack", default="",
                        help="Optional case-insensitive substring filter on pack folder or scene name")
    parser.add_argument("--top", type=int, default=15,
                        help="Number of worst scenes to display (default: 15)")
    parser.add_argument("--json-out", default=None,
                        help="Optional path to write machine-readable JSON audit report")
    # Hard QA regression gate thresholds (Config C4)
    parser.add_argument("--max-mean-excess", type=float, default=0.60,
                        help="Fail gate if multi-actor mean arm excess penetration > N cm (default: 0.60)")
    parser.add_argument("--max-p90-excess", type=float, default=1.50,
                        help="Fail gate if multi-actor P90 arm excess penetration > N cm (default: 1.50)")
    parser.add_argument("--max-gt4-pct", type=float, default=3.50,
                        help="Fail gate if percentage of multi-actor scenes >4cm exceeds N%% (default: 3.50)")
    parser.add_argument("--max-wrist-anom", type=int, default=0,
                        help="Fail gate if wrist hyper-bend anomaly count exceeds N (default: 0)")
    parser.add_argument("--max-missing-oanim", type=int, default=0,
                        help="Fail gate if missing/corrupt .oanim count exceeds N (default: 0)")
    parser.add_argument("--source-only", action="store_true",
                        help="Compare clips with the FK of their source .hkx files (no skeleton dump needed)")
    parser.add_argument("--ref-dir", default=os.path.join(os.path.dirname(__file__), "..", "_ref"),
                        help="[--source-only] Folder with the unpacked source packs (default: _ref)")
    parser.add_argument("--clips-per-pack", type=int, default=0,
                        help="[--source-only] Evenly-spaced clips checked per pack, 0 = all (default: 0)")
    parser.add_argument("--max-source-p90", type=float, default=2.00,
                        help="[--source-only] Fail if any joint's overall P90 error > N cm (default: 2.00)")
    args = parser.parse_args()

    t0 = time.time()
    dist_dir = os.path.abspath(args.dist_dir)
    scenes_root = os.path.join(dist_dir, "data", "scenes")
    anim_dir = os.path.join(dist_dir, "animations")
    if args.source_only:
        sys.exit(run_source_audit(args, anim_dir))
    dump_path = discover_skeleton_dump(args.skeleton_dump)

    if not os.path.isfile(dump_path):
        print(f"[ERROR] Skeleton dump not found: {dump_path}\n"
              "        To create it: start the game with OStimGTA.asi installed, load into the world and press\n"
              "        Right Alt + ;  (saves OStimGTA_skeleton_dump.json), or pass its path via --skeleton-dump.\n"
              "        To check clips against their source files without a dump, use --source-only.", file=sys.stderr)
        sys.exit(2)
    if not os.path.isdir(scenes_root):
        print(f"[ERROR] Scenes directory not found: {scenes_root}", file=sys.stderr)
        sys.exit(2)

    with open(dump_path, "r", encoding="utf-8") as f:
        gta_json = json.load(f)

    all_scene_files = sorted(glob.glob(os.path.join(scenes_root, "**", "*.json"), recursive=True))
    filt = args.pack.strip().lower()
    work_items = []
    for sp in all_scene_files:
        pk = infer_pack_name(sp, scenes_root)
        if filt and (filt not in pk.lower()) and (filt not in os.path.basename(sp).lower()):
            continue
        work_items.append((sp, pk))

    if not work_items:
        print(f"[ERROR] No scene JSONs matched in {scenes_root} (filter={args.pack!r})", file=sys.stderr)
        sys.exit(2)

    if args.workers <= 1 or len(work_items) < 8:
        _init_worker(gta_json, anim_dir, args.sample_frames)
        results = [_audit_one_scene(item) for item in work_items]
    else:
        with ProcessPoolExecutor(
            max_workers=args.workers,
            initializer=_init_worker,
            initargs=(gta_json, anim_dir, args.sample_frames),
        ) as ex:
            results = list(ex.map(_audit_one_scene, work_items, chunksize=max(1, len(work_items) // (args.workers * 4))))

    elapsed = time.time() - t0

    # Aggregate statistics
    json_errors = []
    missing_scenes = []
    multi_res = []
    solo_res = []
    by_pack = defaultdict(list)

    for r in results:
        if "error" in r:
            json_errors.append(r)
        elif "missing_oanim" in r:
            missing_scenes.append(r)
        elif r.get("skipped"):
            continue
        else:
            by_pack[r["pack"]].append(r)
            if r["n_act"] >= 2:
                multi_res.append(r)
            else:
                solo_res.append(r)

    all_valid = multi_res + solo_res
    arm_arr = np.array([r["arm_ex"] for r in multi_res], dtype=np.float64) if multi_res else np.zeros(1)
    sh_mean = float(np.mean([r["sh_mean"] for r in all_valid])) if all_valid else 0.0
    el_mean = float(np.mean([r["el_mean"] for r in all_valid])) if all_valid else 0.0
    ha_mean = float(np.mean([r["ha_ik_mean"] for r in all_valid])) if all_valid else 0.0
    hd_mean = float(np.mean([r["hd_mean"] for r in all_valid])) if all_valid else 0.0

    kiss_z = [v for r in multi_res for v in r["kiss_z"]]
    kiss_3d = [v for r in multi_res for v in r["kiss_3d"]]
    gnd_cnt = sum(1 for r in all_valid if r["gnd_clip"])
    worst_gnd = min((r["worst_gnd_z"] for r in all_valid if r["gnd_clip"]), default=0.0)
    wrist_anom = sum(r["wrist_anom"] for r in all_valid)

    n_multi = len(multi_res)
    arm_mean = float(np.mean(arm_arr)) if n_multi else 0.0
    arm_p90  = float(np.percentile(arm_arr, 90)) if n_multi else 0.0
    arm_p99  = float(np.percentile(arm_arr, 99)) if n_multi else 0.0
    arm_max  = float(np.max(arm_arr)) if n_multi else 0.0
    gt2_cnt  = int(np.sum(arm_arr > 2.0)) if n_multi else 0
    gt4_cnt  = int(np.sum(arm_arr > 4.0)) if n_multi else 0
    gt4_pct  = (100.0 * gt4_cnt / n_multi) if n_multi else 0.0

    print("=" * 116)
    print(f"OSTIMGTA OFFLINE ANIMATION QA AUDIT (Config C4)  |  {len(all_valid)} scenes "
          f"({n_multi} multi-actor, {len(solo_res)} solo) in {elapsed:.1f}s")
    print("=" * 116)
    print(f"  Dist Dir           : {dist_dir}")
    print(f"  Sample Frames      : {args.sample_frames} / scene  |  Workers: {args.workers}")
    print(f"  JSON Errors        : {len(json_errors)}  |  Missing/Corrupt .oanim scenes: {len(missing_scenes)}")
    print(f"  Arm Excess Pen     : mean={arm_mean:.2f} cm | P90={arm_p90:.2f} cm | P99={arm_p99:.2f} cm | max={arm_max:.2f} cm")
    print(f"  Arm Excess Counts  : >2 cm = {gt2_cnt}/{n_multi} ({(100.0*gt2_cnt/max(1,n_multi)):.1f}%)  |  "
          f">4 cm = {gt4_cnt}/{n_multi} ({gt4_pct:.2f}%)")
    print(f"  Joint 3D Errors    : Shoulder={sh_mean:.2f} cm | Elbow={el_mean:.2f} cm | HandIK={ha_mean:.2f} cm | Head={hd_mean:.2f} cm")
    if kiss_z:
        print(f"  True Kiss Mouth    : Z={float(np.mean(kiss_z)):.2f} cm | 3D={float(np.mean(kiss_3d)):.2f} cm ({len(kiss_z)} samples)")
    print(f"  Ground Clip Scenes : {gnd_cnt} (worst Z={worst_gnd:+.1f} cm)  |  Wrist Anomalies: {wrist_anom}")

    if len(by_pack) > 0:
        print("\n" + "-" * 116)
        print(f"  {'Pack / Folder':36s} | {'Scenes':>6s} | {'Mean':>6s} {'P90':>6s} {'Max':>6s} | {'>2c':>4s} {'>4c':>4s} | {'WrAn':>4s}")
        print("  " + "-" * 110)
        for pk in sorted(by_pack.keys()):
            prs = [r for r in by_pack[pk] if r["n_act"] >= 2]
            if not prs:
                print(f"  {pk[:36]:36s} | {len(by_pack[pk]):6d} |    (solo only)")
                continue
            pa = np.array([r["arm_ex"] for r in prs], dtype=np.float64)
            wa = sum(r["wrist_anom"] for r in by_pack[pk])
            print(f"  {pk[:36]:36s} | {len(by_pack[pk]):6d} | {np.mean(pa):5.2f}c {np.percentile(pa,90):5.2f}c {np.max(pa):5.2f}c | "
                  f"{int(np.sum(pa>2.0)):4d} {int(np.sum(pa>4.0)):4d} | {wa:4d}")

    if multi_res and args.top > 0:
        worst = sorted(multi_res, key=lambda r: r["arm_ex"], reverse=True)[:args.top]
        print("\n" + "-" * 116)
        print(f"  TOP {len(worst)} WORST ARM-EXCESS SCENES (cm over Skyrim)")
        print("  " + "-" * 110)
        for r in worst:
            print(f"  {r['scene'][:40]:40s} [{r['pack'][:14]:14s}] | "
                  f"Excess={r['arm_ex']:5.2f}c (Sky={r['raw_sky']:5.2f}c -> IK={r['raw_ik']:5.2f}c) | {r['best_pair']}")

    if missing_scenes:
        print("\n  MISSING / CORRUPT .oanim SCENES (first 10):")
        for m in missing_scenes[:10]:
            print(f"    {m['scene']} [{m['pack']}]: {', '.join(m['missing_oanim'])}")

    # Hard QA Regression Gate
    failures = []
    if len(json_errors) > 0:
        failures.append(f"JSON parse errors: {len(json_errors)} > 0")
    if len(missing_scenes) > args.max_missing_oanim:
        failures.append(f"Missing/corrupt .oanim scenes: {len(missing_scenes)} > {args.max_missing_oanim}")
    if n_multi > 0 and arm_mean > args.max_mean_excess:
        failures.append(f"Mean arm excess: {arm_mean:.2f} cm > {args.max_mean_excess:.2f} cm")
    if n_multi > 0 and arm_p90 > args.max_p90_excess:
        failures.append(f"P90 arm excess: {arm_p90:.2f} cm > {args.max_p90_excess:.2f} cm")
    if n_multi > 0 and gt4_pct > args.max_gt4_pct:
        failures.append(f"Scenes >4cm: {gt4_pct:.2f}% > {args.max_gt4_pct:.2f}%")
    if wrist_anom > args.max_wrist_anom:
        failures.append(f"Wrist anomalies: {wrist_anom} > {args.max_wrist_anom}")

    print("\n" + "=" * 116)
    if failures:
        print("QA GATE VERDICT: [FAIL]")
        for msg in failures:
            print(f"  - {msg}")
    else:
        print("QA GATE VERDICT: [PASS]")
    print("=" * 116)

    if args.json_out:
        summary = {
            "verdict": "FAIL" if failures else "PASS",
            "failures": failures,
            "elapsed_sec": round(elapsed, 2),
            "total_scenes": len(all_valid),
            "multi_actor_scenes": n_multi,
            "solo_scenes": len(solo_res),
            "json_errors": len(json_errors),
            "missing_oanim_scenes": len(missing_scenes),
            "arm_excess_cm": {"mean": arm_mean, "p90": arm_p90, "p99": arm_p99, "max": arm_max, "gt2": gt2_cnt, "gt4": gt4_cnt, "gt4_pct": gt4_pct},
            "joint_err_cm": {"shoulder": sh_mean, "elbow": el_mean, "hand_ik": ha_mean, "head": hd_mean},
            "kiss_mouth_cm": {"z": float(np.mean(kiss_z)) if kiss_z else 0.0, "d3": float(np.mean(kiss_3d)) if kiss_3d else 0.0},
            "ground_clip_scenes": gnd_cnt,
            "worst_ground_z_cm": worst_gnd,
            "wrist_anomalies": wrist_anom,
        }
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(summary, f, indent=2)

    sys.exit(1 if failures else 0)

if __name__ == "__main__":
    main()
