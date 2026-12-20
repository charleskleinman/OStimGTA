#!/usr/bin/env python3
"""
Bakes who-touches-whom contact intervals AND skeleton-inferred source body surfaces of every
scene/speed into data/contact_tracks.bin (read by src/contact_tracks.h, used by
solveActorContactIK in src/skeleton_engine.h and src/body_surface.h).

Usage:
    python tools/bake_contacts.py --dist-dir dist/OStimGTA [--out FILE] [--report FILE.json] [--workers N]
    python tools/bake_contacts.py --dist-dir dist/OStimGTA --dump-surfaces surfaces.json
    python tools/bake_contacts.py --dist-dir dist/OStimGTA --self-test

Re-run it whenever scenes or .oanim clips change: the plugin ignores an actor's track if its clip duration differs.

Method (100% pack-agnostic, skeleton-only — zero external body meshes, zero Blender):
  Pass 1 — Rigid-body motion-coherence anchor scan:
    - Reconstructs full-FPS Skyrim joint positions & bone rotations directly from .oanim clips.
    - Slides 1 s windows (50/50 train/test split) for every hand against every candidate bone segment
      (partner and self). Checks rigid attachment in the target bone's rotating frame:
      facing >= 0.70, local scatter p90 <= 5 mm, 100 ms rigid-velocity direction cosine cos_spin >= 0.90,
      unseen half-window rigid forecast error <= 8 mm; selects best_bone by min RMS displacement error.
    - Projects a 25-point palm skin grid (stand-off 30% metacarpal width, 0.852 female hand scale) to
      estimate the target skin contact point (s, theta, r_skin) in receiver-normalized bone coordinates.
  Pass 2 — Hierarchical robust surface reconstruction:
    - Pools motion-locked skin anchors across all scenes (equal weight per scene) to fit smooth
      8-parameter directional surfaces R_src(s, theta) per (sex, body family) using asymmetric-tail
      IRLS (unbiased within +-10 mm, soft downweight on deep inward grip squeeze, sharp Tukey rejection
      of outward floating outliers).
    - Fits per-subfolder (pack-agnostic) surfaces shrunk hierarchically toward the global inferred
      surface, automatically recovering each animation author's implicit body proportions without
      knowing pack names or loading any body mesh.
  Pass 3 — Outlier-rejected contact track baking (Viterbi):
    - Uses R_src(s, theta) for directional surface clearance on every frame instead of crude fixed
      cylinders.
    - Motion-locked windows within [-32 mm, +22 mm] of R_src receive strong contact evidence
      (CF_MOTION_LOCK); synchronized hands floating > +22 mm outside R_src are rejected as outliers.
    - Marks skin-band contacts with CF_SURFACE_ADAPT so OStimGTA's runtime body_surface.h shifts
      the palm radially by R_GTA(s, theta) - R_src(s, theta) using each NPC's live GM_* bones.

FILE (little endian), version 2 (backwards-compatible reader in src/contact_tracks.h supports v1 & v2):
  Header, 32 bytes:
    char[4] "OCTK"; u32 version (=2); u32 speedCount; u32 actorCount; u32 contactCount; u32 nameBytes;
    u32 fnv1a32 of everything after the header; u32 surfaceCount
  SpeedRec[speedCount], 16 bytes, sorted by key:
    u64 key = fnv1a64(lowercase scene file stem + "#" + decimal speed index); u32 firstActor; u8 actorCount; u8 pad[3]
  ActorRec[actorCount], 12 bytes:
    u32 firstContact; u16 contactCount; u16 surfaceIdx (0xFFFF = none); f32 duration of this actor's clip (s)
  ContactRec[contactCount], 16 bytes, grouped by effector, then by start:
    u8  effTarget   high nibble effector (0 L hand, 1 R hand, 2 mouth, 3 L foot, 4 R foot), low nibble target actor slot
    u8  segment     0..15 = kPartnerSegs of skeleton_engine.h; 16 / 17 = L / R foot (ankle -> toe, not for hands)
    u8  flags       1 named by a scene action, 2 whole clip (start/end/fades meaningless),
                    4 target is the genitals, 8 own body,
                    16 verified by rigid-body motion coherence (CF_MOTION_LOCK),
                    32 eligible for runtime GTA body-surface adaptation (CF_SURFACE_ADAPT)
    u8  confidence  0..255
    u16 start, end  phase in the EFFECTOR actor's clip, 65535 = duration; start > end = runs over the loop point
    u8  fadeIn, fadeOut  10 ms units of clip time, centred on start / end; 0 = hard edge (non-looping clip ends)
    u8  t           mean position along the segment, 255 = joint B
    i8  offset[3]   mean (effector - segment point), 4 mm units, scene axes, Skyrim scale incl. actor scale
    u8  spread      RMS deviation of the offset from its mean, 2 mm units (small = the contact is static)
    u8  action      index into the names, 0 = none
  Names: nameBytes of NUL-terminated action ids, index 0 = ""
  SurfaceProfile[surfaceCount], 360 bytes each (10 families x 36 bytes):
    SurfaceSeg[10] (Head, Neck, UpperChest, UpperTorso, LowerTorso, Pelvis, UArm, FArm, Thigh, Calf):
      f32 c[8]      coefficients in METERS for [1, sc, sc^2, cos(th), sin(th), cos(2th), sin(2th), sc*sin(th)],
                    sc = clamp(s, -0.5, 1.3) - 0.5
      u8  valid     0..255 confidence weight (0 = unreliable / do not adapt)
      u8  flags     bit 0 = central left-right symmetric segment
      u16 scenes    independent scene count contributing to this family
"""

import argparse
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from functools import lru_cache
import glob
import json
import os
import struct
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from audit_animations import (  # noqa: E402
    load_oanim, reconstruct_skyrim_pose, K_SKY_REST_OFF, K_SKY_PARENT, K_CONTACT_JOINTS,
    SLOT_PELVIS, SLOT_SPINE0, SLOT_SPINE1, SLOT_SPINE2, SLOT_NECK, SLOT_HEAD,
    SLOT_L_UPPERARM, SLOT_L_FOREARM, SLOT_L_HAND, SLOT_R_UPPERARM, SLOT_R_FOREARM, SLOT_R_HAND,
    SLOT_L_THIGH, SLOT_L_CALF, SLOT_L_FOOT, SLOT_L_TOE0, SLOT_R_THIGH, SLOT_R_CALF, SLOT_R_FOOT, SLOT_R_TOE0,
    CJOINT_L_PALM, CJOINT_R_PALM, CJOINT_HEAD_TOP,
)

VERSION = 2
SAMPLE_FPS = 15.0
SCENE_SCALE = 0.96            # runtime default; only divides per-actor scene offsets
SKYRIM_TO_METERS = 1.0 / 70.0  # strutil::kSkyrimToMeters
CJOINT_MOUTH = K_CONTACT_JOINTS
HEAD_TO_MOUTH = np.array([0.0, 0.10, -0.05])

# kPartnerSegs of skeleton_engine.h (jA, jB, rFlesh) + feet
SEGS = [
    (SLOT_HEAD, CJOINT_HEAD_TOP, 0.11), (SLOT_NECK, SLOT_HEAD, 0.07), (SLOT_SPINE2, SLOT_NECK, 0.135),
    (SLOT_SPINE1, SLOT_SPINE2, 0.14), (SLOT_SPINE0, SLOT_SPINE1, 0.13), (SLOT_PELVIS, SLOT_SPINE0, 0.15),
    (SLOT_L_UPPERARM, SLOT_L_FOREARM, 0.07), (SLOT_R_UPPERARM, SLOT_R_FOREARM, 0.07),
    (SLOT_L_FOREARM, SLOT_L_HAND, 0.06), (SLOT_R_FOREARM, SLOT_R_HAND, 0.06),
    (SLOT_L_HAND, CJOINT_L_PALM, 0.06), (SLOT_R_HAND, CJOINT_R_PALM, 0.06),
    (SLOT_L_THIGH, SLOT_L_CALF, 0.11), (SLOT_R_THIGH, SLOT_R_CALF, 0.11),
    (SLOT_L_CALF, SLOT_L_FOOT, 0.07), (SLOT_R_CALF, SLOT_R_FOOT, 0.07),
    (SLOT_L_FOOT, SLOT_L_TOE0, 0.05), (SLOT_R_FOOT, SLOT_R_TOE0, 0.05),
]
NSEG = len(SEGS)
SEG_A = np.array([s[0] for s in SEGS])
SEG_B = np.array([s[1] for s in SEGS])
SEG_R = np.array([s[2] for s in SEGS])
ARM_SEGS = {6, 7, 8, 9, 10, 11}

EFF_LH, EFF_RH, EFF_MOUTH, EFF_LF, EFF_RF = range(5)
HAND, MOUTH, FOOT = (EFF_LH, EFF_RH), (EFF_MOUTH,), (EFF_LF, EFF_RF)
SELF_HAND_SEGS = (0, 1, 2, 3, 4, 5, 12, 13, 14, 15)

F_ACTION, F_FULL, F_GENITAL, F_SELF, F_MOTION, F_SURFACE = 1, 2, 4, 8, 16, 32

# Clearance (m) that still counts as contact without / with an action naming the segment
REACH_GEO = {HAND: 0.045, MOUTH: 0.045, FOOT: 0.03}
REACH_ACT, REACH_GENITAL = 0.10, 0.22
REACH_BREAST, REACH_TOY = 0.16, 0.30  # breasts stand off the spine segments; a toy is held away from the body
SWITCH_COST = 0.15   # seconds of a fully convincing contact
MIN_CONTACT = 0.20   # s
FADE = 0.30          # s
MIN_CONF = 0.30

# ---------------------------------------------------------------------------------------------------------------------
#  Body Surface Families & Canonical Skyrim Rest Frames (must match src/body_surface.h 1:1!)
# ---------------------------------------------------------------------------------------------------------------------
SURF_FAM_COUNT = 10
SURF_FAM_NAMES = (
    "Head", "Neck", "UpperChest", "UpperTorso", "LowerTorso",
    "Pelvis", "UArm", "FArm", "Thigh", "Calf",
)
SEG_TO_FAM = {
    0: 0, 1: 1, 2: 2, 3: 3, 4: 4, 5: 5,
    6: 6, 7: 6, 8: 7, 9: 7,
    12: 8, 13: 8, 14: 9, 15: 9,
}
FAM_SYMM = (True, True, True, True, True, True, False, False, False, False)
FAM_CLAMP_M = (
    (0.060, 0.130), (0.035, 0.095), (0.045, 0.200), (0.045, 0.200), (0.050, 0.200),
    (0.065, 0.220), (0.025, 0.085), (0.020, 0.070), (0.040, 0.145), (0.025, 0.095),
)
FAM_PRIOR_R0_M = (0.092, 0.062, 0.118, 0.115, 0.115, 0.132, 0.048, 0.038, 0.085, 0.052)

# Canonical Skyrim left-hand metacarpal offsets from wrist at rest (full size, meters, char space; matches self_touch.h)
K_SKY_BASE_L = np.array([
    [+0.0243, +0.0392, -0.0420],  # Thumb
    [+0.0000, +0.0575, -0.1113],  # Index
    [-0.0155, +0.0306, -0.1131],  # Middle
    [-0.0210, +0.0038, -0.1142],  # Ring
    [-0.0194, -0.0233, -0.1126],  # Pinky
], dtype=np.float64)
FEMALE_HAND_SCALE = 0.852

# 25-point palm surface grid in local hand coordinates (units of metacarpal width; -0.30 along back-of-hand normal)
PALM_GRID = np.array(
    [[x, -0.30, z] for x in (-0.27, -0.135, 0.0, 0.135, 0.27)
     for z in (-0.32, -0.16, 0.0, 0.16, 0.32)],
    dtype=np.float64,
)

# Motion-coherence thresholds (meters, matching OARE-Motion-Check + outlier rejection)
MOTION_P90_MAX = 0.005       # 5 mm local rigid scatter
MOTION_FACING_MIN = 0.70     # palm facing target bone
MOTION_COS_MIN = 0.90        # 100 ms rigid-body velocity direction cosine
MOTION_FUT_MAX = 0.008       # 8 mm unseen half-window rigid prediction error
OUTLIER_OUT_MAX = 0.022      # +22 mm outside reconstructed skin -> floating synchronized outlier!
OUTLIER_IN_MIN = -0.032      # -32 mm inside reconstructed skin -> deep non-surface overlap


def _make_hand_rest(side):
    mx = 1.0 if side == 0 else -1.0
    kn = K_SKY_BASE_L[1:5].copy()
    kn[:, 0] *= mx
    width = float(np.linalg.norm(kn[0] - kn[-1]))
    palm_off = 0.55 * kn.mean(0)
    ez = kn.mean(0)
    ez /= np.linalg.norm(ez)
    ex = kn[-1] - kn[0]
    ex -= np.dot(ex, ez) * ez
    ex /= np.linalg.norm(ex)
    ey = np.cross(ez, ex) if side == 0 else np.cross(ex, ez)  # outward back-of-hand normal
    ey /= np.linalg.norm(ey)
    return palm_off, width, np.column_stack([ex, ey, ez])


HAND_REST = (_make_hand_rest(0), _make_hand_rest(1))

# (seg_idx, jA, jB, rot_slot, side_sign, s_lo, s_hi, reach_m, vertical)
SURFACE_SEG_SPECS = (
    (0,  SLOT_HEAD,       CJOINT_HEAD_TOP, SLOT_HEAD,       +1, -0.20, 1.15, 0.165, True),
    (1,  SLOT_NECK,       SLOT_HEAD,       SLOT_NECK,       +1, -0.10, 1.10, 0.125, True),
    (2,  SLOT_SPINE2,     SLOT_NECK,       SLOT_SPINE2,     +1,  0.05, 0.95, 0.220, True),
    (3,  SLOT_SPINE1,     SLOT_SPINE2,     SLOT_SPINE1,     +1,  0.00, 1.00, 0.225, True),
    (4,  SLOT_SPINE0,     SLOT_SPINE1,     SLOT_SPINE0,     +1,  0.00, 1.00, 0.215, True),
    (5,  SLOT_PELVIS,     SLOT_SPINE0,     SLOT_PELVIS,     +1, -0.60, 1.25, 0.235, True),
    (6,  SLOT_L_UPPERARM, SLOT_L_FOREARM,  SLOT_L_UPPERARM, -1,  0.15, 0.88, 0.145, False),
    (7,  SLOT_R_UPPERARM, SLOT_R_FOREARM,  SLOT_R_UPPERARM, +1,  0.15, 0.88, 0.145, False),
    (8,  SLOT_L_FOREARM,  SLOT_L_HAND,     SLOT_L_FOREARM,  -1,  0.15, 0.80, 0.125, False),
    (9,  SLOT_R_FOREARM,  SLOT_R_HAND,     SLOT_R_FOREARM,  +1,  0.15, 0.80, 0.125, False),
    (12, SLOT_L_THIGH,    SLOT_L_CALF,     SLOT_L_THIGH,    -1,  0.15, 0.85, 0.190, False),
    (13, SLOT_R_THIGH,    SLOT_R_CALF,     SLOT_R_THIGH,    +1,  0.15, 0.85, 0.190, False),
    (14, SLOT_L_CALF,     SLOT_L_FOOT,     SLOT_L_CALF,     -1,  0.15, 0.85, 0.145, False),
    (15, SLOT_R_CALF,     SLOT_R_FOOT,     SLOT_R_CALF,     +1,  0.15, 0.85, 0.145, False),
)
SURF_SPEC_BY_SEG = {sp[0]: sp for sp in SURFACE_SEG_SPECS}


def _build_seg_rest(spec):
    idx, jA, jB, _rot, side_sign, _slo, _shi, _reach, vert = spec
    v = K_SKY_REST_OFF[jB].astype(np.float64)
    L = 0.140 if idx == 5 else float(np.linalg.norm(v))
    if vert:
        return L, np.eye(3, dtype=np.float64)
    ez = v / L
    fwd = np.array([0.0, 1.0, 0.0], dtype=np.float64)
    ey = fwd - np.dot(fwd, ez) * ez
    ey /= np.linalg.norm(ey)
    out = np.array([float(side_sign), 0.0, 0.0], dtype=np.float64)
    ex = out - np.dot(out, ez) * ez - np.dot(out, ey) * ey
    ex /= np.linalg.norm(ex)
    return L, np.column_stack([ex, ey, ez])


SEG_REST = {sp[0]: _build_seg_rest(sp) for sp in SURFACE_SEG_SPECS}


def _basis_8(s, th):
    sc = np.clip(s, -0.5, 1.3) - 0.5
    return np.column_stack([
        np.ones_like(sc), sc, sc * sc,
        np.cos(th), np.sin(th), np.cos(2.0 * th), np.sin(2.0 * th), sc * np.sin(th),
    ])


def eval_surface_m(coef, s, th, fam):
    """Evaluate parametric surface radius in METERS, clamped to anatomical sanity bounds."""
    lo, hi = FAM_CLAMP_M[fam]
    sc = np.clip(s, -0.5, 1.3) - 0.5
    val = (
        coef[0] + coef[1] * sc + coef[2] * sc * sc
        + coef[3] * np.cos(th) + coef[4] * np.sin(th)
        + coef[5] * np.cos(2.0 * th) + coef[6] * np.sin(2.0 * th)
        + coef[7] * sc * np.sin(th)
    )
    return np.clip(val, lo, hi)


def fit_surface_irls(s, th, r_m, w_samp, symm, prior_coef, prior_strength=1.5, iters=15):
    """Unbiased asymmetric-tail IRLS surface fit (in meters).
    Symmetric weight 1.0 inside [-10 mm, +10 mm] (zero global bias), gentle downweight on deep
    inward grip compression (< -10 mm), sharp Tukey drop on outward floating outliers (> +14 mm).
    """
    X = _basis_8(s, th)
    active = [0, 1, 2, 4, 5, 7] if symm else [0, 1, 2, 3, 4, 5, 6, 7]
    Xa = X[:, active]
    pa = prior_coef[active].copy()
    reg_scales = np.array([0.20, 1.2, 5.0, 1.2, 1.2, 2.5, 2.5, 3.5], dtype=np.float64)[active]
    P_mat = np.diag(reg_scales * prior_strength)
    w = w_samp.astype(np.float64).copy()
    coef_a = pa.copy()
    d_in = 0.010    # 10 mm symmetric core
    d_out1 = 0.010  # 10 mm outward Huber hinge
    d_out2 = 0.016  # 16 mm outward Tukey drop-off
    for _ in range(iters):
        WXa = Xa * w[:, None]
        A = Xa.T @ WXa + P_mat
        b = WXa.T @ r_m + P_mat @ pa
        coef_a = np.linalg.solve(A, b)
        diff = r_m - Xa @ coef_a
        abs_d = np.abs(diff)
        h_neg = np.where(abs_d <= d_in, 1.0, 0.55 * d_in / np.maximum(abs_d, 1e-6))
        h_pos = np.where(
            diff <= d_out1, 1.0,
            np.where(diff <= d_out2, d_out1 / np.maximum(diff, 1e-6),
                     (d_out1 * d_out2) / np.maximum(diff * diff, 1e-9)),
        )
        w = w_samp * np.where(diff < 0.0, h_neg, h_pos)
    out = np.zeros(8, dtype=np.float64)
    out[active] = coef_a
    return out


# ---------------------------------------------------------------------------------------------------------------------
#  Action -> (effectors, "actor" = the action's actor touches the target / "target" = the other way round,
#             segments, genital)
# ---------------------------------------------------------------------------------------------------------------------
_HIP, _HEAD, _NECK = (5, 4, 12, 13), (0, 1), (1, 0, 2)
_BODY, _BREAST, _GEN = (2, 3, 4, 5), (2, 3), (5, 12, 13)
_LEG, _HANDS, _FEET = (12, 13, 14, 15), (10, 11, 8, 9), (14, 15, 16, 17)
_HUG = (0, 1, 2, 3, 4, 5, 6, 7)


def _build_priors():
    p = defaultdict(list)

    def add(names, effs, segs, genital=False, who="actor"):
        for n in names.split():
            p[n].append((effs, who, tuple(segs), genital))

    add("holdinghip", HAND, _HIP)
    add("holdinghead pattinghead strokinghead pullinghair holdingchin", HAND, _HEAD)
    add("holdingneck choking", HAND, _NECK)
    add("holdingbody massaging washing bathing", HAND, _BODY)
    add("holdingarm", HAND, (6, 7, 8, 9, 10, 11))
    add("holdinghand", HAND, _HANDS)
    add("holdinghand", HAND, _HANDS, who="target")
    add("holdingleg", HAND, _LEG)
    add("holdingthigh", HAND, (12, 13, 5))
    add("holdingfoot ticklingfoot", HAND, (14, 15))
    add("gropingbreast gropingchest breastslapping 3pp_gropingbreast", HAND, _BREAST)
    add("gropingbutt spanking 3pp_gropingbutt", HAND, _HIP)
    add("hugging cuddling", HAND, _HUG)
    add("handjob malemasturbation femalemasturbation vaginalfingering vaginalfisting analfingering analfisting "
        "vulvalrubbing gropingtesticles vaginaltoying analtoying 3pp_femalemasturbation 3pp_vaginalfingering "
        "3pp_gropingtesticles", HAND, _GEN, True)
    add("oralfingering oraltoying", HAND, (0, 1))
    add("kissing frenchkissing 3pp_kissing", MOUTH, _HEAD)
    add("kissing frenchkissing 3pp_kissing", MOUTH, _HEAD, who="target")
    add("kissingcheek lickingear", MOUTH, _HEAD)
    add("kissingneck vampirebiting", MOUTH, _NECK)
    add("kissinghand", MOUTH, _HANDS)
    add("kissingfoot", MOUTH, _FEET)
    add("lickingnipple suckingnipple", MOUTH, _BREAST)
    add("blowjob deepthroating penilelicking testicularlicking vulvallicking vulvaleating rimjob anallicking "
        "3pp_cunnilingus 3pp_kissfellatio1 3pp_kissfellatio2 3pp_lickingpenis", MOUTH, _GEN, True)
    add("breastsmothering", MOUTH, _BREAST, who="target")
    add("buttsmothering rubbingpenisagainstface", MOUTH, _GEN, True, who="target")
    add("footjob", FOOT, _GEN, True)
    add("grindingfoot", FOOT, _GEN, True, who="target")
    add("leglocking", FOOT, (5, 4, 3, 12, 13))
    return dict(p)


PRIORS = _build_priors()
TYPOS = {
    "holdinead": "holdinghead", "holdinleg": "holdingleg", "fingeringmouth": "oralfingering",
    "holdingboddy": "holdingbody", "holdinglegbody": "holdingleg", "vaginafingering": "vaginalfingering",
    "holdinghigh": "holdingthigh", "vulvalicking": "vulvallicking",
}


def load_action_aliases(actions_dir):
    al = dict(TYPOS)
    for p in glob.glob(os.path.join(actions_dir, "*.json")):
        with open(p, encoding="utf-8-sig") as f:
            d = json.load(f)
        i = os.path.splitext(os.path.basename(p))[0].lower()
        al[i] = i
        for a in d.get("aliases", []):
            al[str(a).lower()] = i
    return al


# ---------------------------------------------------------------------------------------------------------------------
#  Poses & Bone Rotations
# ---------------------------------------------------------------------------------------------------------------------
def _qrot_batch(q, v):
    u, w = q[:, :3], q[:, 3:4]
    t = 2.0 * np.cross(u, v)
    return v + w * t + np.cross(u, t)


def _qslerp_half(a, b):
    b = np.where(np.sum(a * b, axis=1, keepdims=True) < 0.0, -b, b)
    s = a + b
    return s / np.maximum(np.linalg.norm(s, axis=1, keepdims=True), 1e-12)


def _q2m_batch(q):
    x, y, z, w = q[..., 0], q[..., 1], q[..., 2], q[..., 3]
    xx, yy, zz = x * x, y * y, z * z
    xy, xz, yz = x * y, x * z, y * z
    wx, wy, wz = w * x, w * y, w * z
    M = np.empty(q.shape[:-1] + (3, 3), dtype=np.float64)
    M[..., 0, 0] = 1.0 - 2.0 * (yy + zz)
    M[..., 0, 1] = 2.0 * (xy - wz)
    M[..., 0, 2] = 2.0 * (xz + wy)
    M[..., 1, 0] = 2.0 * (xy + wz)
    M[..., 1, 1] = 1.0 - 2.0 * (xx + zz)
    M[..., 1, 2] = 2.0 * (yz - wx)
    M[..., 2, 0] = 2.0 * (xz - wy)
    M[..., 2, 1] = 2.0 * (yz + wx)
    M[..., 2, 2] = 1.0 - 2.0 * (xx + yy)
    return M


def reconstruct_batch(oa, actor_scale):
    """reconstruct_skyrim_pose for all frames at once, plus the mouth point. [nFrames, 26, 3]"""
    sc = actor_scale if actor_scale > 0.25 else 1.0
    n = oa["nFrames"]
    qd, hs, rrot = oa["qdelta"], oa["has_slot"], oa["rrot"]
    q_pelv = qd[:, SLOT_PELVIS] if hs[SLOT_PELVIS] else rrot
    rot = lambda s: qd[:, s] if hs[s] else q_pelv
    out = np.zeros((n, K_CONTACT_JOINTS + 1, 3))
    out[:, 0] = oa["rpos"] * sc
    if oa["spine0_off"] is not None:
        off0 = oa["spine0_off"]
    else:
        off0 = _qrot_batch(_qslerp_half(q_pelv, rot(SLOT_SPINE0)), np.broadcast_to(K_SKY_REST_OFF[1], (n, 3)))
    out[:, 1] = out[:, 0] + off0 * sc
    for s in range(2, 22):
        p = K_SKY_PARENT[s]
        out[:, s] = out[:, p] + _qrot_batch(rot(p), np.broadcast_to(K_SKY_REST_OFF[s] * sc, (n, 3)))
    q_head = qd[:, SLOT_HEAD] if hs[SLOT_HEAD] else rrot
    for j, par, q in ((CJOINT_L_PALM, SLOT_L_HAND, rot(SLOT_L_HAND)), (CJOINT_R_PALM, SLOT_R_HAND, rot(SLOT_R_HAND)),
                      (CJOINT_HEAD_TOP, SLOT_HEAD, q_head)):
        out[:, j] = out[:, par] + _qrot_batch(q, np.broadcast_to(K_SKY_REST_OFF[j] * sc, (n, 3)))
    out[:, CJOINT_MOUTH] = out[:, SLOT_HEAD] + _qrot_batch(q_head, np.broadcast_to(HEAD_TO_MOUTH * sc, (n, 3)))
    return out


def _extract_q22(oa):
    """Returns canonical bone delta quaternions [nFrames, 22, 4] float32 (missing slots -> pelvis)."""
    qd, hs, rrot = oa["qdelta"], oa["has_slot"], oa["rrot"]
    qp = qd[:, SLOT_PELVIS] if hs[SLOT_PELVIS] else rrot
    out = np.empty((oa["nFrames"], 22, 4), dtype=np.float32)
    for s in range(22):
        out[:, s] = qd[:, s] if hs[s] else qp
    return out


_G = {}


def _init_worker(anim_dir, scenes_root, aliases, names, surfaces=None, surface_idx=None):
    _G.clear()
    _G.update(
        anim_dir=anim_dir,
        scenes_root=scenes_root,
        aliases=aliases,
        names=names,
        surfaces=surfaces,
        surface_idx=surface_idx,
    )
    _pose_of.cache_clear()


@lru_cache(maxsize=64)
def _pose_of(stem, scale):
    p = os.path.join(_G["anim_dir"], stem + ".oanim")
    oa = load_oanim(p)
    if oa is None:
        return None
    with open(p, "rb") as f:
        looping = (struct.unpack("<4sIIffIHHf4I", f.read(48))[2] & 2) != 0
    return (
        reconstruct_batch(oa, scale).astype(np.float32),
        _extract_q22(oa),
        float(oa["dur"]),
        float(oa["fps"]),
        looping,
    )


def _resolve_stem(speeds, si, actor, slot):
    """Mirror of GraphTable::animFileFor."""
    ai = actor.get("animationIndex")
    ai = slot if ai is None or ai < 0 else int(ai)
    eff = 0 if actor.get("singleSpeed") else si
    base = str(speeds[eff]["animation"]).lower()
    for s in (f"{base}_{ai}", f"{str(speeds[0]['animation']).lower()}_{ai}", f"{base}_{slot}"):
        if os.path.isfile(os.path.join(_G["anim_dir"], s + ".oanim")):
            return s
    return None


def _place_pose_and_rot(pose, q22, actor):
    """Apply per-actor scene offset & yaw to positions [T,26,3] and bone rotations [T,22,3,3]."""
    o = actor.get("offset")
    R22 = _q2m_batch(q22.astype(np.float64))
    if not isinstance(o, dict):
        return pose, R22
    off = np.array([float(o.get(k, 0.0)) for k in "xyz"], dtype=np.float64) * SKYRIM_TO_METERS / SCENE_SCALE
    yaw = -np.radians(float(o.get("r", o.get("rot", 0.0))))
    c, s = np.cos(yaw), np.sin(yaw)
    Ryaw = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]], dtype=np.float64)
    piv = pose[:, :1].astype(np.float64) * np.array([1.0, 1.0, 0.0])
    p_out = ((pose.astype(np.float64) - piv) @ Ryaw.T + piv + off).astype(np.float32)
    R_out = np.einsum("ij,tsjk->tsik", Ryaw, R22)
    return p_out, R_out


def _pack_of(path):
    root = _G.get("scenes_root")
    if not root:
        return "_root"
    rel = os.path.relpath(path, root)
    return rel.split(os.sep)[0] if os.sep in rel else "_root"


def _actor_sex(actor):
    s = str(actor.get("intendedSex", "any")).strip().lower()
    return s if s in ("female", "male") else "any"


def _seg_dist(p, a, b):
    """p [..,1,3], a/b [..,S,3] -> distance, t, offset"""
    ab = b - a
    t = np.clip(np.sum((p - a) * ab, -1) / np.maximum(np.sum(ab * ab, -1), 1e-9), 0.0, 1.0)
    off = p - (a + t[..., None] * ab)
    return np.linalg.norm(off, axis=-1), t, off


def _viterbi(cost, dt, loop):
    """cost [T, S] for S states, state 0 = none. Returns the state per step."""
    n = len(cost)
    c = np.concatenate([cost, cost, cost]) * dt if loop else cost * dt
    T, S = c.shape
    back = np.zeros((T, S), np.int32)
    acc = c[0].copy()
    idx = np.arange(S)
    for k in range(1, T):
        b = int(np.argmin(acc))
        sw = acc[b] + SWITCH_COST
        stay = acc <= sw
        back[k] = np.where(stay, idx, b)
        acc = np.where(stay, acc, sw) + c[k]
    path = np.empty(T, np.int32)
    path[-1] = int(np.argmin(acc))
    for k in range(T - 1, 0, -1):
        path[k - 1] = back[k, path[k]]
    return path[n:2 * n] if loop else path


def _runs(path, loop):
    """[(state, start, end)] with end exclusive; a looping run may have end > len(path)."""
    n = len(path)
    cut = np.flatnonzero(path != np.roll(path, 1)) if loop else \
        np.concatenate([[0], np.flatnonzero(path[1:] != path[:-1]) + 1])
    if len(cut) == 0:
        return [(int(path[0]), 0, n)]
    ends = np.append(cut[1:], cut[0] + n if loop else n)
    return [(int(path[a]), int(a), int(b)) for a, b in zip(cut, ends)]


# ---------------------------------------------------------------------------------------------------------------------
#  Rigid-Body Motion-Coherence Detector (shared by Pass 1 scan & Pass 3 bake)
# ---------------------------------------------------------------------------------------------------------------------
def _detect_motion_windows(clips, sexes, scales):
    """Runs skeleton-only rigid-body motion-coherence detection on one scene speed.
    clips: list of (pose [T,26,3], R22 [T,22,3,3], dur, fps, looping)
    Returns list of winning best_bone window dicts:
      {ai, hand, bi, seg_idx, fam, kind, tgt_sex, t_start, t_end, s_pt, theta_pt, r_skin_m, cos_spin, p90_m, fut_rig_m}
    """
    n_act = len(clips)
    winners = []
    for ai in range(n_act):
        poseA, RA, durA, _fpsA, _loopA = clips[ai]
        nA = len(poseA)
        if nA < 12 or durA < 0.45:
            continue
        fps = max(1, int(round((nA - 1) / max(durA, 1e-3))))
        lag = max(1, int(round(0.1 * fps)))
        if fps < 4:
            continue
        tA = np.linspace(0.0, durA, nA)

        for hand in (0, 1):
            palm_off, width_raw, F_hand = HAND_REST[hand]
            factor = FEMALE_HAND_SCALE if sexes[ai] == "female" else 1.0
            jH = SLOT_L_HAND if hand == 0 else SLOT_R_HAND
            Rh = RA[:, jH]
            H = Rh @ F_hand
            c = poseA[:, jH].astype(np.float64) + np.einsum("tij,j->ti", Rh, palm_off * (factor * scales[ai]))
            width = width_raw * factor * scales[ai]
            win_cands = {}

            for bi in range(n_act):
                same = (ai == bi)
                poseB, RB, durB, _fpsB, _loopB = clips[bi]
                nB = len(poseB)
                # Partner motion coherence requires matching clip duration (non-phase-locked loops cannot rigidly match)
                if not same and abs(durA - durB) >= 0.05:
                    continue
                if nB == nA:
                    pB = poseB.astype(np.float64)
                    rB = RB
                else:
                    idxB = np.clip(np.rint(tA / max(durB, 1e-6) * (nB - 1)).astype(int), 0, nB - 1)
                    pB = poseB[idxB].astype(np.float64)
                    rB = RB[idxB]

                kind = "solo" if n_act == 1 else ("self" if same else "partner")
                scB = scales[bi]

                for spec in SURFACE_SEG_SPECS:
                    seg_idx, jA, _jB, rot_slot, _side_sign, slo, shi, reach_m, _vert = spec
                    if same and seg_idx in (6, 7, 8, 9):
                        if (seg_idx in (6, 8) and hand == 0) or (seg_idx in (7, 9) and hand == 1):
                            continue
                    L_m, F_seg = SEG_REST[seg_idx]
                    P = pB[:, jA]
                    R = rB[:, rot_slot] @ F_seg
                    u = np.einsum("ti,tij->tj", c - P, R) / scB
                    rho = np.linalg.norm(u[:, :2], axis=-1)
                    s = u[:, 2] / L_m
                    Hy_loc = np.einsum("ti,tij->tj", H[:, :, 1], R)
                    facing = np.sum(Hy_loc[:, :2] * u[:, :2], axis=-1) / np.maximum(rho, 1e-6)
                    near = (s >= slo) & (s <= shi) & (rho >= 0.020) & (rho <= reach_m) & (facing >= 0.35)
                    if not near.any():
                        continue

                    for st in range(0, nA - 1, fps):
                        en = min(st + fps, nA - 1)
                        if en - st < fps * 0.5:
                            continue
                        mid = st + (en - st + 1) // 2
                        tr = slice(st, mid)
                        if (mid - st) <= lag or near[tr].mean() < 0.8:
                            continue
                        med_face = float(np.median(facing[tr]))
                        if med_face < MOTION_FACING_MIN:
                            continue
                        ut = u[tr]
                        med = np.median(ut, axis=0)
                        p90 = float(np.percentile(np.linalg.norm(ut - med, axis=-1), 90))
                        if p90 > MOTION_P90_MAX:
                            continue
                        pred_tr = P[tr] + scB * np.einsum("tij,j->ti", R[tr], med)
                        du = c[tr][lag:] - c[tr][:-lag]
                        dj = pred_tr[lag:] - pred_tr[:-lag]
                        n_du = np.linalg.norm(du, axis=-1)
                        n_dj = np.linalg.norm(dj, axis=-1)
                        ok = (n_du >= 0.001) & (n_dj >= 0.001)
                        if ok.mean() < 0.3:
                            continue
                        cos_spin = float(np.mean(np.sum(du[ok] * dj[ok], axis=-1) / (n_du[ok] * n_dj[ok])))
                        if cos_spin < MOTION_COS_MIN:
                            continue
                        err_step = float(np.sqrt(np.mean(np.sum((du - dj) ** 2, axis=-1))))
                        te = slice(mid, en + 1)
                        pred_te = P[te] + scB * np.einsum("tij,j->ti", R[te], med)
                        fut_rig = float(np.median(np.linalg.norm(c[te] - pred_te, axis=-1)) / scB)
                        if fut_rig > MOTION_FUT_MAX:
                            continue

                        D = R[tr].transpose(0, 2, 1) @ H[tr]
                        trial = ut[:, None, :] + ((PALM_GRID * width) @ D.transpose(0, 2, 1)) / scB
                        k_probe = int(np.argmin(np.median(np.linalg.norm(trial[:, :, :2], axis=-1), axis=0)))
                        pt = np.median(trial[:, k_probe], axis=0)
                        r_skin_m = float(np.hypot(pt[0], pt[1]))
                        theta_pt = float(np.arctan2(pt[1], pt[0]))
                        s_pt = float(pt[2] / L_m)
                        win_cands.setdefault(st, []).append((err_step, {
                            "ai": ai, "hand": hand, "bi": bi,
                            "seg_idx": seg_idx, "fam": SEG_TO_FAM[seg_idx],
                            "kind": kind, "tgt_sex": sexes[bi],
                            "t_start": st * durA / max(1, nA - 1),
                            "t_end": en * durA / max(1, nA - 1),
                            "s_pt": s_pt, "theta_pt": theta_pt, "r_skin_m": r_skin_m,
                            "cos_spin": cos_spin, "p90_m": p90, "fut_rig_m": fut_rig,
                        }))
            for lst in win_cands.values():
                lst.sort(key=lambda x: x[0])
                winners.append(lst[0][1])
    return winners


# ---------------------------------------------------------------------------------------------------------------------
#  Pass 1 (Scan Motion Anchors) & Pass 2 (Reconstruct Body Surfaces)
# ---------------------------------------------------------------------------------------------------------------------
def _scan_scene_motion(path):
    sid = os.path.splitext(os.path.basename(path))[0].lower()
    pack = _pack_of(path)
    try:
        with open(path, encoding="utf-8-sig") as f:
            sc = json.load(f)
    except Exception:
        return pack, []
    actors = [a if isinstance(a, dict) else {} for a in sc.get("actors", [])]
    speeds = [s for s in sc.get("speeds", []) if isinstance(s, dict) and s.get("animation")]
    if not actors or not speeds or len(actors) > 8:
        return pack, []
    scales = [min(1.15, max(0.85, float(a.get("scale", 1.0)))) for a in actors]
    sexes = [_actor_sex(a) for a in actors]
    out = []
    for si in range(len(speeds)):
        clips = []
        ok_all = True
        for i, a in enumerate(actors):
            stem = _resolve_stem(speeds, si, a, i)
            c = _pose_of(stem, scales[i]) if stem else None
            if c is None:
                ok_all = False
                break
            p_pl, r_pl = _place_pose_and_rot(c[0], c[1], a)
            clips.append((p_pl, r_pl, c[2], c[3], c[4]))
        if not ok_all:
            continue
        for w in _detect_motion_windows(clips, sexes, scales):
            if w["tgt_sex"] not in ("female", "male"):
                continue
            lo, hi = FAM_CLAMP_M[w["fam"]]
            if w["r_skin_m"] < lo * 0.6 or w["r_skin_m"] > hi * 1.25:
                continue
            out.append((
                pack, sid, w["kind"], w["tgt_sex"], w["fam"],
                w["s_pt"], w["theta_pt"], w["r_skin_m"],
            ))
    return pack, out


def fit_surface_profiles(anchors, packs):
    """Pass 2: Hierarchical robust reconstruction of source Skyrim body surfaces (meters).
    Returns (surfaces_list, surface_idx_map, summary_dict).
      surfaces_list[idx] = list of 10 dicts: {c: float[8], valid: 0..255, flags: u8, scenes: u16}
      surface_idx_map[(pack, sex)] = idx (uint16)
    """
    # Group anchors by (sex, fam) globally and by (pack, sex, fam)
    by_glob = defaultdict(list)
    by_pack = defaultdict(list)
    for pack, sid, kind, sex, fam, s_pt, th_pt, r_m in anchors:
        rec = (sid, kind, s_pt, th_pt, r_m)
        by_glob[(sex, fam)].append(rec)
        by_pack[(pack, sex, fam)].append(rec)

    def _fit_group(recs, fam, prior_coef, prior_strength):
        if not recs:
            return prior_coef.copy(), 0
        sc_counts = Counter(r[0] for r in recs)
        s_arr = np.array([r[2] for r in recs], dtype=np.float64)
        th_arr = np.array([r[3] for r in recs], dtype=np.float64)
        r_arr = np.array([r[4] for r in recs], dtype=np.float64)
        w_arr = np.array(
            [(1.0 / sc_counts[r[0]]) * (1.0 if r[1] == "partner" else 0.4) for r in recs],
            dtype=np.float64,
        )
        coef = fit_surface_irls(s_arr, th_arr, r_arr, w_arr, FAM_SYMM[fam], prior_coef, prior_strength=prior_strength)
        return coef, len(sc_counts)

    # 1. Global surfaces per (sex, fam)
    glob_prof = {}
    for sex in ("female", "male"):
        segs = []
        for fam in range(SURF_FAM_COUNT):
            prior = np.zeros(8, dtype=np.float64)
            prior[0] = FAM_PRIOR_R0_M[fam]
            recs = by_glob.get((sex, fam), [])
            if len(recs) < 4:
                segs.append({"c": prior, "valid": 0, "flags": 1 if FAM_SYMM[fam] else 0, "scenes": 0})
                continue
            coef, n_sc = _fit_group(recs, fam, prior, prior_strength=1.5)
            conf = int(round(255.0 * min(1.0, n_sc / 5.0))) if n_sc >= 2 else 0
            segs.append({"c": coef, "valid": conf, "flags": 1 if FAM_SYMM[fam] else 0, "scenes": n_sc})
        glob_prof[sex] = segs

    # 2. Per-pack surfaces (hierarchically shrunk toward global)
    surfaces = []
    surface_idx = {}
    summary = {"global": {}, "packs": {}}

    for sex in ("female", "male"):
        summary["global"][sex] = {
            SURF_FAM_NAMES[f]: {
                "scenes": glob_prof[sex][f]["scenes"],
                "valid": glob_prof[sex][f]["valid"],
                "r_mid_outer_mm": round(float(eval_surface_m(glob_prof[sex][f]["c"], 0.5, 0.0, f)) * 1000.0, 1),
                "r_mid_front_mm": round(float(eval_surface_m(glob_prof[sex][f]["c"], 0.5, 0.5 * np.pi, f)) * 1000.0, 1),
                "r_mid_back_mm": round(float(eval_surface_m(glob_prof[sex][f]["c"], 0.5, -0.5 * np.pi, f)) * 1000.0, 1),
                "r_s30_outer_mm": round(float(eval_surface_m(glob_prof[sex][f]["c"], 0.3, 0.0, f)) * 1000.0, 1),
                "r_s70_outer_mm": round(float(eval_surface_m(glob_prof[sex][f]["c"], 0.7, 0.0, f)) * 1000.0, 1),
            }
            for f in range(SURF_FAM_COUNT)
        }

    all_packs = sorted(set(packs) | {"_global"})
    for pack in all_packs:
        pack_sex_segs = {}
        for sex in ("female", "male"):
            segs = []
            for fam in range(SURF_FAM_COUNT):
                g_seg = glob_prof[sex][fam]
                recs = [] if pack == "_global" else by_pack.get((pack, sex, fam), [])
                n_sc_p = len({r[0] for r in recs})
                if n_sc_p < 2:
                    segs.append({
                        "c": g_seg["c"].copy(),
                        "valid": g_seg["valid"],
                        "flags": g_seg["flags"],
                        "scenes": g_seg["scenes"],
                    })
                else:
                    coef, n_sc = _fit_group(recs, fam, g_seg["c"], prior_strength=3.0)
                    eff_sc = n_sc + 0.5 * g_seg["scenes"]
                    conf = int(round(255.0 * min(1.0, eff_sc / 5.0)))
                    segs.append({
                        "c": coef,
                        "valid": conf,
                        "flags": 1 if FAM_SYMM[fam] else 0,
                        "scenes": n_sc,
                    })
            pack_sex_segs[sex] = segs
            surface_idx[(pack, sex)] = len(surfaces)
            surfaces.append(segs)

        # Neutral "any" profile = average of female & male with 0.6x confidence
        any_segs = []
        for fam in range(SURF_FAM_COUNT):
            sf, sm = pack_sex_segs["female"][fam], pack_sex_segs["male"][fam]
            c_avg = 0.5 * (sf["c"] + sm["c"])
            v_avg = int(round(0.6 * min(sf["valid"], sm["valid"])))
            any_segs.append({
                "c": c_avg,
                "valid": v_avg,
                "flags": sf["flags"],
                "scenes": min(sf["scenes"], sm["scenes"]),
            })
        surface_idx[(pack, "any")] = len(surfaces)
        surfaces.append(any_segs)

        if pack != "_global":
            summary["packs"][pack] = {
                "female_thigh_mm": {
                    "scenes": pack_sex_segs["female"][8]["scenes"],
                    "s30": round(float(eval_surface_m(pack_sex_segs["female"][8]["c"], 0.3, 0.0, 8)) * 1000.0, 1),
                    "s50": round(float(eval_surface_m(pack_sex_segs["female"][8]["c"], 0.5, 0.0, 8)) * 1000.0, 1),
                    "s70": round(float(eval_surface_m(pack_sex_segs["female"][8]["c"], 0.7, 0.0, 8)) * 1000.0, 1),
                },
                "male_thigh_mm": {
                    "scenes": pack_sex_segs["male"][8]["scenes"],
                    "s50": round(float(eval_surface_m(pack_sex_segs["male"][8]["c"], 0.5, 0.0, 8)) * 1000.0, 1),
                },
            }

    return surfaces, surface_idx, summary


# ---------------------------------------------------------------------------------------------------------------------
#  Pass 3 — One Scene Contact Track Baking (Viterbi + Directional Surface + Motion-Lock + Outlier Rejection)
# ---------------------------------------------------------------------------------------------------------------------
def _scene_actions(sc, n_act):
    """(effector tuple, effector actor, target actor, segs, genital, name)"""
    out = []
    for a in sc.get("actions", []):
        if not isinstance(a, dict):
            continue
        name = _G["aliases"].get(str(a.get("type", "")).lower())
        src = a.get("actor", 0)
        tgt = a.get("target", src)
        if name is None or not (0 <= src < n_act and 0 <= tgt < n_act):
            continue
        for effs, who, segs, gen in PRIORS.get(name, ()):
            x, y = (src, tgt) if who == "actor" else (tgt, src)
            if x == y and effs != HAND:
                continue
            out.append((effs, x, y, segs, gen, name))
    return out


def bake_scene(path):
    sid = os.path.splitext(os.path.basename(path))[0].lower()
    pack = _pack_of(path)
    try:
        with open(path, encoding="utf-8-sig") as f:
            sc = json.load(f)
    except Exception as ex:
        return sid, None, {"error": str(ex)}
    actors = [a if isinstance(a, dict) else {} for a in sc.get("actors", [])]
    speeds = [s for s in sc.get("speeds", []) if isinstance(s, dict) and s.get("animation")]
    n_act = len(actors)
    if not actors or not speeds or n_act > 8:
        return sid, None, {"error": "no actors/speeds"}
    transition = bool(sc.get("destination")) or sc.get("isTransition") is True
    actions = _scene_actions(sc, n_act)
    scales = [min(1.15, max(0.85, float(a.get("scale", 1.0)))) for a in actors]
    sexes = [_actor_sex(a) for a in actors]

    s_idx_map = _G.get("surface_idx") or {}
    actor_surf_idx = [
        s_idx_map.get((pack, sx), s_idx_map.get(("_global", sx), 0xFFFF))
        for sx in sexes
    ]

    baked, checks, spreads = [], [], []
    motion_stats = Counter()
    for si in range(len(speeds)):
        clips = []
        for i, a in enumerate(actors):
            stem = _resolve_stem(speeds, si, a, i)
            c = _pose_of(stem, scales[i]) if stem else None
            if c is None:
                clips.append(None)
            else:
                p_pl, r_pl = _place_pose_and_rot(c[0], c[1], a)
                clips.append((p_pl, r_pl, c[2], c[3], c[4]))
        if any(c is None for c in clips):
            baked.append(None)
            continue
        baked.append(_bake_speed(
            clips, n_act, transition, actions, sexes, scales, actor_surf_idx,
            checks if si == 0 else None, spreads, motion_stats,
        ))
    return sid, baked, {"actions": checks, "n_act": n_act, "spread": spreads, "motion": dict(motion_stats)}


def _bake_speed(clips, n_act, transition, actions, sexes, scales, actor_surf_idx, checks, spreads, motion_stats):
    surfaces = _G.get("surfaces")
    # Detect rigid-body motion-locked windows for this speed, and classify inlier vs floating outlier
    motion_wins = _detect_motion_windows(clips, sexes, scales)
    # Map (ai, hand) -> list of (bi, seg_idx, t_start, t_end, is_inlier, is_outlier)
    mw_by_hand = defaultdict(list)
    for w in motion_wins:
        sidx = actor_surf_idx[w["bi"]]
        inlier = True
        outlier = False
        if surfaces is not None and sidx < len(surfaces):
            seg_surf = surfaces[sidx][w["fam"]]
            if seg_surf["valid"] >= 64:
                r_surf = float(eval_surface_m(seg_surf["c"], w["s_pt"], w["theta_pt"], w["fam"]))
                dr = w["r_skin_m"] - r_surf
                if dr > OUTLIER_OUT_MAX:
                    inlier = False
                    outlier = True
                    motion_stats["rejected_floating_outliers"] += 1
                elif dr < OUTLIER_IN_MIN:
                    inlier = False
                    motion_stats["rejected_deep_outliers"] += 1
                else:
                    motion_stats["accepted_motion_inliers"] += 1
            else:
                motion_stats["accepted_motion_nosurf"] += 1
        mw_by_hand[(w["ai"], w["hand"])].append((w["bi"], w["seg_idx"], w["t_start"], w["t_end"], inlier, outlier))

    result = []
    for ai in range(n_act):
        pose_a, R_a, dur, fps, looping = clips[ai]
        loop = looping and not transition
        K = max(2, int(round(dur * SAMPLE_FPS)))
        times = (np.arange(K) + 0.5) * dur / K if loop else np.linspace(0.0, dur, K)
        dt = dur / K
        same = all(abs(c[2] - dur) < 0.02 for c in clips)
        loops = [0] if same or not loop else [0, 1, 2, 3, 5, 8, 13, 21]
        idx_a = np.clip(np.rint(times * fps).astype(int), 0, len(pose_a) - 1)
        own = pose_a[idx_a]
        own_R = R_a[idx_a]

        # Segment endpoints + (for loop 0) target bone rotations at sampled times
        segA = np.empty((len(loops), K, n_act, NSEG, 3), np.float32)
        segB = np.empty_like(segA)
        rot_l0 = [None] * n_act
        for bi in range(n_act):
            pb, rb, db, fb, lb = clips[bi]
            for m, l in enumerate(loops):
                tb = times + l * dur
                tb = np.mod(tb, db) if (lb and not transition) else np.minimum(tb, db)
                if bi == ai and m == 0:
                    P = own
                    if rot_l0[bi] is None:
                        rot_l0[bi] = own_R
                else:
                    ib = np.clip(np.rint(tb * fb).astype(int), 0, len(pb) - 1)
                    P = pb[ib]
                    if m == 0:
                        rot_l0[bi] = rb[ib]
                segA[m, :, bi] = P[:, SEG_A]
                segB[m, :, bi] = P[:, SEG_B]
        segA = segA.reshape(len(loops), K, -1, 3)
        segB = segB.reshape(len(loops), K, -1, 3)
        tgt_of = np.repeat(np.arange(n_act), NSEG)
        seg_of = np.tile(np.arange(NSEG), n_act)
        n_cand = len(tgt_of)

        # Per-effector clearance (upgraded with directional reconstructed surfaces R_src(s, theta) for hands!)
        eff_data = []
        for eff in range(5):
            if eff in HAND:
                palm = own[:, CJOINT_L_PALM if eff == EFF_LH else CJOINT_R_PALM]
                wrist = own[:, SLOT_L_HAND if eff == EFF_LH else SLOT_R_HAND]
                d_palm, t, off = _seg_dist(palm[None, :, None], segA, segB)
                d_wrist = _seg_dist(wrist[None, :, None], segA, segB)[0]
                d = np.minimum(d_palm, d_wrist)
            else:
                if eff == EFF_MOUTH:
                    p = own[:, CJOINT_MOUTH]
                else:
                    a, b = (SLOT_L_FOOT, SLOT_L_TOE0) if eff == EFF_LF else (SLOT_R_FOOT, SLOT_R_TOE0)
                    p = 0.5 * (own[:, a] + own[:, b])
                d, t, off = _seg_dist(p[None, :, None], segA, segB)
            worst = np.argmax(d, axis=0)[None]
            d = np.take_along_axis(d, worst, 0)[0]
            clr = d - SEG_R[seg_of]

            # Directional reconstructed source surface clearance for hands on surface-modeled segments
            if eff in HAND and surfaces is not None:
                palm_off, width_raw, F_hand = HAND_REST[eff]
                factor = FEMALE_HAND_SCALE if sexes[ai] == "female" else 1.0
                jH = SLOT_L_HAND if eff == EFF_LH else SLOT_R_HAND
                Rh = own_R[:, jH]
                H_y = np.einsum("tij,j->ti", Rh, F_hand[:, 1])
                c_palm = own[:, jH].astype(np.float64) + np.einsum("tij,j->ti", Rh, palm_off * (factor * scales[ai]))
                skin_standoff = 0.30 * width_raw * factor * scales[ai]

                for bi in range(n_act):
                    sidx = actor_surf_idx[bi]
                    if sidx >= len(surfaces):
                        continue
                    prof = surfaces[sidx]
                    scB = scales[bi]
                    rB = rot_l0[bi]
                    for spec in SURFACE_SEG_SPECS:
                        seg_idx, jA, _jB, rot_slot, _ss, slo, shi, _reach, _vert = spec
                        fam = SEG_TO_FAM[seg_idx]
                        s_seg = prof[fam]
                        if s_seg["valid"] < 64:
                            continue
                        col = bi * NSEG + seg_idx
                        L_m, F_seg = SEG_REST[seg_idx]
                        P_b = segA[0, :, col].astype(np.float64)
                        R_s = rB[:, rot_slot] @ F_seg
                        u = np.einsum("ti,tij->tj", c_palm - P_b, R_s) / scB
                        rho = np.linalg.norm(u[:, :2], axis=-1)
                        s_val = u[:, 2] / L_m
                        th_val = np.arctan2(u[:, 1], u[:, 0])
                        r_src = eval_surface_m(s_seg["c"], s_val, th_val, fam) * scB
                        # Account for palm half-thickness when palm faces the bone
                        Hy_loc = np.einsum("ti,tij->tj", H_y, R_s)
                        facing = np.sum(Hy_loc[:, :2] * u[:, :2], axis=-1) / np.maximum(rho, 1e-6)
                        rho_skin = np.maximum(0.015, rho * scB - skin_standoff * np.clip(facing, 0.0, 1.0))
                        # Only replace cylinder radius inside the segment's modeled axial range (smooth edge blend)
                        in_s = np.clip((s_val - (slo - 0.10)) / 0.10, 0.0, 1.0) * np.clip(((shi + 0.10) - s_val) / 0.10, 0.0, 1.0)
                        w_surf = (s_seg["valid"] / 255.0) * in_s
                        clr_dir = np.minimum(rho_skin, d[:, col]) - r_src
                        # Keep worst-case multi-loop penalty if loops disagree
                        extra_loop = np.maximum(0.0, d[:, col] - np.linalg.norm(off[0, :, col], axis=-1))
                        clr[:, col] = (1.0 - w_surf) * clr[:, col] + w_surf * (clr_dir + extra_loop)

            eff_data.append((d, clr, t[0], off[0]))

        contacts = []
        for eff in range(5):
            group = HAND if eff in HAND else (MOUTH if eff == EFF_MOUTH else FOOT)
            d, clr, t, off = eff_data[eff]
            reach = np.full(n_cand, REACH_GEO[group])
            bonus = np.zeros(n_cand)
            act_name = np.zeros(n_cand, int)
            act_gen = np.zeros(n_cand, bool)
            allowed = np.ones(n_cand, bool)
            if group == HAND:
                allowed &= seg_of < 16
                allowed &= (tgt_of != ai) | np.isin(seg_of, SELF_HAND_SEGS)
                bonus[np.isin(seg_of, list(ARM_SEGS))] = 0.3
            else:
                allowed &= tgt_of != ai

            for effs, x, y, segs, gen, name in actions:
                if x != ai or eff not in effs:
                    continue
                m = (tgt_of == y) & np.isin(seg_of, segs) & allowed
                if not m.any():
                    continue
                r = REACH_GENITAL if gen else REACH_ACT
                if segs == _BREAST:
                    r = REACH_BREAST
                elif name in ("vaginaltoying", "analtoying"):
                    r = REACH_TOY
                if len(effs) == 2:
                    med = [np.median(np.min(eff_data[e][1][:, m], axis=1)) for e in effs]
                    if med[effs.index(eff)] > min(med) + 0.06:
                        r = REACH_GEO[group]
                reach[m] = np.maximum(reach[m], r)
                bonus[m] = -0.5
                act_name[m] = _G["names"][name]
                act_gen[m] = gen

            # Per-frame motion-coherence bonus (inliers) and penalty (floating outliers)
            motion_in = np.zeros((K, n_cand), dtype=bool)
            motion_out = np.zeros((K, n_cand), dtype=bool)
            if eff in HAND:
                for bi_w, seg_w, ts_w, te_w, is_in, is_out in mw_by_hand.get((ai, eff), ()):
                    col = bi_w * NSEG + seg_w
                    if not allowed[col]:
                        continue
                    fmask = (times >= ts_w - 0.5 * dt) & (times <= te_w + 0.5 * dt)
                    if is_in:
                        motion_in[fmask, col] = True
                    elif is_out:
                        motion_out[fmask, col] = True

            score = np.maximum(0.0, clr) + 0.5 * d
            # Motion-locked inliers beat competing non-synchronous adjacent bones cleanly
            score_eff = np.where(motion_in, score - 0.030, score)
            best = np.min(np.where(allowed, score_eff, 9.0), axis=1, keepdims=True)
            cost = np.clip((clr - reach - 0.015) / 0.03, -1.0, 4.0) + 3.0 * (score_eff - best) + bonus
            cost = np.where(motion_in, np.minimum(cost, -0.35) - 0.40, cost)
            cost = np.where(motion_out, cost + 0.85, cost)
            cost = np.where(allowed, cost, 99.0)

            near = np.flatnonzero(np.min(cost, axis=0) < 0.0)
            if len(near) == 0:
                continue
            states = np.concatenate([np.zeros((K, 1)), cost[:, near]], axis=1)
            all_runs = runs = _runs(_viterbi(states, dt, loop), loop)
            runs = [(s, a, b) for s, a, b in runs if s == 0 or (b - a) * dt >= min(MIN_CONTACT, 0.5 * dur)]
            runs = [r for r in runs if r[0] != 0]
            for s, a, b in runs:
                c = near[s - 1]
                idx = np.arange(a, b) % K
                geo = float(np.mean(np.clip((0.12 - clr[idx, c]) / 0.09, 0.0, 1.0)))
                mot_frac = float(motion_in[idx, c].mean())
                is_mot = mot_frac >= 0.25
                if act_name[c]:
                    conf = 0.55 + 0.45 * geo
                else:
                    conf = 0.9 * geo
                if is_mot:
                    conf = max(conf, 0.72 + 0.25 * geo)
                if conf < MIN_CONF:
                    continue
                full = (b - a) >= K
                ln = (b - a) * dt

                def edge(at_start):
                    if full or (not loop and (a == 0 if at_start else b == K)):
                        return 0.0
                    nb = [r for r in all_runs if (r[2] % K == a % K if at_start else r[1] % K == b % K)]
                    return min([FADE, ln] + [(r[2] - r[1]) * dt for r in nb])

                mean = off[idx, c].mean(0)
                spread = float(np.sqrt(np.mean(np.sum((off[idx, c] - mean) ** 2, -1))))
                spreads.append((eff, spread))

                tgt_bi = int(tgt_of[c])
                seg_i = int(seg_of[c])
                can_surf = False
                if eff in HAND and seg_i in SEG_TO_FAM and surfaces is not None:
                    sidx = actor_surf_idx[tgt_bi]
                    if sidx < len(surfaces) and surfaces[sidx][SEG_TO_FAM[seg_i]]["valid"] >= 64:
                        med_clr = float(np.median(clr[idx, c]))
                        if -0.040 <= med_clr <= 0.028:
                            can_surf = True

                flags = (
                    (F_ACTION if act_name[c] else 0)
                    | (F_FULL if full else 0)
                    | (F_GENITAL if act_gen[c] else 0)
                    | (F_SELF if tgt_bi == ai else 0)
                    | (F_MOTION if is_mot else 0)
                    | (F_SURFACE if can_surf else 0)
                )
                q16 = lambda x: int(round(min(1.0, max(0.0, x)) * 65535))
                contacts.append((
                    (eff << 4) | tgt_bi, seg_i, flags, int(round(min(1.0, conf) * 255)),
                    q16(a / K), q16((b / K) if b <= K else (b - K) / K),
                    min(255, int(round(edge(True) * 100))), min(255, int(round(edge(False) * 100))),
                    int(round(float(t[idx, c].mean()) * 255)),
                    *[int(np.clip(round(v / 0.004), -127, 127)) for v in mean],
                    min(255, int(round(spread / 0.002))), int(act_name[c]),
                ))
        result.append((dur, actor_surf_idx[ai], contacts))

        if checks is not None:
            for effs, x, y, segs, gen, name in actions:
                if x != ai:
                    continue
                m = (tgt_of == y) & np.isin(seg_of, segs)
                best = min(float(np.min(eff_data[e][1][:, m])) for e in effs)
                hit = any((c[0] >> 4) in effs and (c[0] & 15) == y and c[1] in segs for c in contacts)
                other = any((c[0] >> 4) in effs for c in contacts)
                checks.append((name, effs[0], hit, round(best, 3), other))
    return result


# ---------------------------------------------------------------------------------------------------------------------
#  File I/O (v2)
# ---------------------------------------------------------------------------------------------------------------------
def fnv1a64(b):
    h = 0xcbf29ce484222325
    for c in b:
        h = ((h ^ c) * 0x100000001b3) & 0xffffffffffffffff
    return h


def fnv1a32(b):
    h = 0x811c9dc5
    for c in b:
        h = ((h ^ c) * 0x01000193) & 0xffffffff
    return h


def pack_surfaces(surfaces):
    """Serialize list of SurfaceProfile (each 10 x 36 bytes = 360 bytes)."""
    buf = bytearray()
    for prof in surfaces:
        assert len(prof) == SURF_FAM_COUNT
        for seg in prof:
            c = seg["c"]
            buf += struct.pack(
                "<8fBBH",
                float(c[0]), float(c[1]), float(c[2]), float(c[3]),
                float(c[4]), float(c[5]), float(c[6]), float(c[7]),
                int(min(255, max(0, seg["valid"]))),
                int(seg["flags"]) & 0xFF,
                int(min(65535, max(0, seg["scenes"]))),
            )
    return bytes(buf)


def write_file(path, scenes, names, surfaces=()):
    """scenes: {scene id: [None | [(dur, surfaceIdx, contacts) per actor] per speed]}"""
    recs = sorted((fnv1a64(f"{sid}#{si}".encode("utf-8")), sp)
                  for sid, sps in scenes.items() for si, sp in enumerate(sps) if sp is not None)
    for a, b in zip(recs, recs[1:]):
        if a[0] == b[0]:
            raise SystemExit("scene key hash collision")
    sb, ab, cb, na, nc = bytearray(), bytearray(), bytearray(), 0, 0
    for key, sp in recs:
        sb += struct.pack("<QIB3x", key, na, len(sp))
        for dur, sidx, cs in sp:
            ab += struct.pack("<IHHf", nc, len(cs), int(sidx) & 0xFFFF, dur)
            for c in cs:
                cb += struct.pack("<4B2H3B3b2B", *c)
            na, nc = na + 1, nc + len(cs)
    nb = b"".join(n.encode() + b"\0" for n in names)
    sfb = pack_surfaces(surfaces)
    body = bytes(sb + ab + cb) + nb + sfb
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path + ".tmp", "wb") as f:
        f.write(struct.pack("<4s7I", b"OCTK", VERSION, len(recs), na, nc, len(nb), fnv1a32(body), len(surfaces)) + body)
    os.replace(path + ".tmp", path)
    return len(recs), na, nc, 32 + len(body)


def self_test(files, anim_dir, scenes_root):
    worst = 0.0
    rng = np.random.default_rng(1)
    sample = rng.choice(files, min(40, len(files)), replace=False)
    for p in sample:
        with open(p, encoding="utf-8-sig") as f:
            s = json.load(f)
        oa = load_oanim(os.path.join(anim_dir, f"{s['speeds'][0]['animation']}_0.oanim".lower()))
        if oa is None:
            continue
        for sp in (oa["spine0_off"], None):  # v2 and v1 reconstruction
            o2 = dict(oa, spine0_off=sp)
            b = reconstruct_batch(o2, 1.03)
            for fi in (0, oa["nFrames"] // 2, oa["nFrames"] - 1):
                worst = max(worst, float(np.abs(b[fi, :K_CONTACT_JOINTS] - reconstruct_skyrim_pose(o2, fi, 1.03)).max()))
    print(f"batch vs audit_animations.reconstruct_skyrim_pose: max difference {worst * 1000:.6f} mm")
    # Also check SurfaceProfile packing size == 360 bytes
    dummy = [{"c": np.zeros(8), "valid": 128, "flags": 0, "scenes": 3} for _ in range(SURF_FAM_COUNT)]
    assert len(pack_surfaces([dummy])) == 360
    print("SurfaceProfile binary layout check: 360 bytes/profile OK")
    return worst < 1e-6


def bake_dist(dist_dir, workers=None, log=print, progress=None, cancel=None):
    """Bakes <dist_dir>/data/contact_tracks.bin (v2, with motion-inferred surfaces).
    progress(done, total) is called periodically; cancel: threading.Event to stop early."""
    anim_dir = os.path.join(dist_dir, "animations")
    data = os.path.join(dist_dir, "data")
    scenes_root = os.path.join(data, "scenes")
    files = sorted(glob.glob(os.path.join(scenes_root, "**", "*.json"), recursive=True))
    aliases = load_action_aliases(os.path.join(data, "actions"))
    used = sorted(PRIORS)
    names = {n: i + 1 for i, n in enumerate(used)}
    n_workers = workers or max(1, (os.cpu_count() or 4) - 2)
    total_steps = max(1, 2 * len(files))

    # Pass 1: Scan rigid-body motion-locked skin anchors across all scenes
    anchors = []
    packs = set()
    with ProcessPoolExecutor(
        n_workers, initializer=_init_worker, initargs=(anim_dir, scenes_root, aliases, names)
    ) as ex:
        for k, (pack, anc) in enumerate(ex.map(_scan_scene_motion, files, chunksize=16)):
            if cancel is not None and cancel.is_set():
                ex.shutdown(cancel_futures=True)
                return None
            packs.add(pack)
            if anc:
                anchors.extend(anc)
            if progress is not None and (k + 1) % 100 == 0:
                progress(k + 1, total_steps)

    # Pass 2: Reconstruct global & per-pack directional body surfaces (zero external meshes)
    surfaces, surface_idx, _surf_summary = fit_surface_profiles(anchors, packs)
    log(f"[Contacts] Motion scan: {len(anchors)} anchors across {len(packs)} pack groups -> {len(surfaces)} surface profiles")

    # Pass 3: Bake outlier-rejected contact tracks using reconstructed directional surfaces
    scenes = {}
    with ProcessPoolExecutor(
        n_workers, initializer=_init_worker,
        initargs=(anim_dir, scenes_root, aliases, names, surfaces, surface_idx),
    ) as ex:
        for k, (sid, baked, _inf) in enumerate(ex.map(bake_scene, files, chunksize=8)):
            if cancel is not None and cancel.is_set():
                ex.shutdown(cancel_futures=True)
                return None
            if baked is not None:
                scenes[sid] = baked
            if progress is not None and (k + 1) % 100 == 0:
                progress(len(files) + k + 1, total_steps)

    out = os.path.join(data, "contact_tracks.bin")
    nsp, _na, nc, size = write_file(out, scenes, [""] + used, surfaces)
    log(f"[Contacts] v2: {len(scenes)} scenes, {nsp} speeds, {nc} contacts, {len(surfaces)} surfaces ({size} B) -> {out}")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dist-dir", required=True, help="folder with animations/ and data/")
    ap.add_argument("--out", help="default: <dist-dir>/data/contact_tracks.bin")
    ap.add_argument("--report", help="write counts and the list of disagreeing scenes as JSON")
    ap.add_argument("--dump-surfaces", help="write reconstructed body surface summary as JSON")
    ap.add_argument("--workers", type=int, default=max(1, (os.cpu_count() or 4) - 2))
    ap.add_argument("--filter", default="", help="only scenes whose path contains this (test bakes)")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()

    anim_dir = os.path.join(a.dist_dir, "animations")
    data = os.path.join(a.dist_dir, "data")
    scenes_root = os.path.join(data, "scenes")
    files = sorted(glob.glob(os.path.join(scenes_root, "**", "*.json"), recursive=True))
    files = [f for f in files if a.filter.lower() in f.lower()]
    if a.self_test:
        sys.exit(0 if self_test(files, anim_dir, scenes_root) else 1)

    aliases = load_action_aliases(os.path.join(data, "actions"))
    used = sorted(PRIORS)
    names = {n: i + 1 for i, n in enumerate(used)}
    t0 = time.time()

    # Pass 1
    anchors = []
    packs = set()
    with ProcessPoolExecutor(
        a.workers, initializer=_init_worker, initargs=(anim_dir, scenes_root, aliases, names)
    ) as ex:
        for k, (pack, anc) in enumerate(ex.map(_scan_scene_motion, files, chunksize=16)):
            packs.add(pack)
            if anc:
                anchors.extend(anc)
            if (k + 1) % 1000 == 0:
                print(f"  [Pass 1/2] {k + 1}/{len(files)} scenes, {len(anchors)} motion anchors, {time.time() - t0:.0f} s", flush=True)

    # Pass 2
    surfaces, surface_idx, surf_summary = fit_surface_profiles(anchors, packs)
    print(f"  [Surfaces] {len(anchors)} anchors -> {len(surfaces)} profiles ({len(packs)} packs) in {time.time() - t0:.1f} s", flush=True)
    if a.dump_surfaces:
        with open(a.dump_surfaces, "w", encoding="utf-8") as f:
            json.dump(surf_summary, f, indent=2)

    # Pass 3
    scenes, info = {}, {}
    motion_tot = Counter()
    with ProcessPoolExecutor(
        a.workers, initializer=_init_worker,
        initargs=(anim_dir, scenes_root, aliases, names, surfaces, surface_idx),
    ) as ex:
        for k, (sid, baked, inf) in enumerate(ex.map(bake_scene, files, chunksize=8)):
            info[sid] = inf
            motion_tot.update(inf.get("motion", {}))
            if baked is not None:
                if sid in scenes:
                    print(f"WARN: duplicate scene id {sid}")
                scenes[sid] = baked
            if (k + 1) % 1000 == 0:
                print(f"  [Pass 2/2] {k + 1}/{len(files)} scenes, {time.time() - t0:.0f} s", flush=True)

    out = a.out or os.path.join(data, "contact_tracks.bin")
    nsp, na, nc, size = write_file(out, scenes, [""] + used, surfaces)

    rep = {
        "version": VERSION,
        "scenes": len(files),
        "errors": {s: i["error"] for s, i in info.items() if "error" in i},
        "missing_clip_speeds": sum(sp is None for v in scenes.values() for sp in v),
        "speeds": nsp, "actors": na, "contacts": nc, "surfaces": len(surfaces), "bytes": size,
        "motion_anchors": len(anchors),
        "motion_filter": dict(motion_tot),
    }
    cnt = Counter()
    for sps in scenes.values():
        for sp in sps:
            for ai, (_dur, _sidx, cs) in enumerate(sp or []):
                hands = {c[0] >> 4 for c in cs if (c[0] >> 4) < 2}
                cnt["hands"] += 2
                cnt["hands_with_contact"] += len(hands)
                cnt["solo_hands"] += 2 * (len(sp) == 1)
                cnt["solo_hands_with_contact"] += len(hands) * (len(sp) == 1)
                for c in cs:
                    e = "hand" if (c[0] >> 4) < 2 else ("mouth" if (c[0] >> 4) == 2 else "foot")
                    cnt[e + "_contacts"] += 1
                    cnt[e + "_contacts_from_action"] += bool(c[2] & F_ACTION)
                    cnt[e + "_contacts_full_clip"] += bool(c[2] & F_FULL)
                    cnt[e + "_contacts_self"] += bool(c[2] & F_SELF)
                    cnt[e + "_contacts_motion_lock"] += bool(c[2] & F_MOTION)
                    cnt[e + "_contacts_surface_adapt"] += bool(c[2] & F_SURFACE)
    rep["counts"] = dict(cnt)
    per, bad = defaultdict(Counter), defaultdict(list)
    grp = {EFF_LH: "hand", EFF_MOUTH: "mouth", EFF_LF: "foot"}
    for sid, i in info.items():
        for name, e0, hit, best, other in i.get("actions", []):
            for k in (grp[e0], name):
                per[k]["total"] += 1
                per[k]["agree"] += hit
                per[k]["touch"] += hit and best <= 0.045
            if not hit:
                bad[grp[e0]].append((sid, name, best, other))
    rep["agreement"] = {k: f"{v['agree']}/{v['total']}" for k, v in sorted(per.items())}
    rep["agreement_without_action_reach"] = {k: per[k]["touch"] for k in grp.values()}
    rep["disagree_scenes"] = {k: len({b[0] for b in v}) for k, v in bad.items()}
    for e, n in ((HAND, "hand"), (MOUTH, "mouth"), (FOOT, "foot")):
        sp = [s for i in info.values() for x, s in i.get("spread", []) if x in e]
        if sp:
            rep[f"{n}_offset_rms_cm_p50_p90"] = [round(float(np.percentile(sp, q)) * 100, 1) for q in (50, 90)]
    print(json.dumps(rep, indent=1))
    print(f"{out}: {size} bytes, {time.time() - t0:.0f} s")
    if a.report:
        rep["disagreements"] = {k: sorted(v, key=lambda b: -b[2]) for k, v in bad.items()}
        rep["surface_summary"] = surf_summary
        with open(a.report, "w", encoding="utf-8") as f:
            json.dump(rep, f, indent=1)


if __name__ == "__main__":
    main()
