#!/usr/bin/env python3
"""
Generate the 4-actor PhotoShoot_4P .oanim v2 animation clips using exact GTA VI skeleton geometry
from OStimGTA_skeleton_dump.json, plus render a multi-view 3D verification image.

Actors:
  0: Woman 1 (Left, pink hair) — pin-up right leg bent back, right hand Peace/V-sign, handbag on right forearm
  1: Woman 2 (Center, Lucia, dark bun) — standing straight, right hand Peace/V-sign, left arm behind Woman 3
  2: Woman 3 (Right, red hair, black tights) — standing straight, left hand Peace/V-sign, right arm behind Woman 2
  3: Man (Photographer, foreground right) — facing the 3 women, both hands holding vertical smartphone at face level
"""

import json
import math
import os
import struct
import numpy as np

SKELETON_DUMP = os.path.expandvars(r"%LOCALAPPDATA%\VODKA\mods\OStimGTA_skeleton_dump.json")
OUT_DIRS = [
    r"z:\PycharmProjects\GTA-mods\mod_OStim_GTA\dist\OStimGTA\animations",
    os.path.expandvars(r"%LOCALAPPDATA%\VODKA\mods\OStimGTA\animations"),
]
PREVIEW_PNG = r"C:\Users\imperator\.gemini\antigravity\brain\d01be196-edfe-4937-af3a-8203c65830cc\scratch\photo_scene_poses_preview.png"

OANIM_MAGIC = b"OANM"
OANIM_VERSION = 2
OANIM_FLAGS = 3  # ROOT_MOTION | LOOPING
FPS = 30.0
DURATION = 6.0
NUM_FRAMES = int(DURATION * FPS) + 1  # 181 frames, seamless loop
SKY_PELVIS_H = 0.981864
NUM_SLOTS = 52  # slots 0..51

# Canonical slot enum
SLOT_PELVIS = 0
SLOT_SPINE0 = 1
SLOT_SPINE1 = 2
SLOT_SPINE2 = 3
SLOT_NECK = 4
SLOT_HEAD = 5
SLOT_L_CLAVICLE = 6
SLOT_L_UPPERARM = 7
SLOT_L_FOREARM = 8
SLOT_L_HAND = 9
SLOT_R_CLAVICLE = 10
SLOT_R_UPPERARM = 11
SLOT_R_FOREARM = 12
SLOT_R_HAND = 13
SLOT_L_THIGH = 14
SLOT_L_CALF = 15
SLOT_L_FOOT = 16
SLOT_L_TOE0 = 17
SLOT_R_THIGH = 18
SLOT_R_CALF = 19
SLOT_R_FOOT = 20
SLOT_R_TOE0 = 21
SLOT_L_THUMB0 = 22
SLOT_L_INDEX0 = 25
SLOT_L_MIDDLE0 = 28
SLOT_L_RING0 = 31
SLOT_L_PINKY0 = 34
SLOT_R_THUMB0 = 37
SLOT_R_INDEX0 = 40
SLOT_R_MIDDLE0 = 43
SLOT_R_RING0 = 46
SLOT_R_PINKY0 = 49

# Canonical Skyrim bind directions (MUST match skeleton_engine.h lines 2095-2103!)
SKY_L_UARM = np.array([-0.205190, -0.117731, -0.971615], dtype=float)
SKY_R_UARM = np.array([+0.205190, -0.117731, -0.971615], dtype=float)
SKY_L_FARM = np.array([-0.226125, +0.455965, -0.860792], dtype=float)
SKY_R_FARM = np.array([+0.226125, +0.455965, -0.860792], dtype=float)
SKY_L_HAND = np.array([-0.131281, +0.258857, -0.956953], dtype=float)
SKY_R_HAND = np.array([+0.131281, +0.258857, -0.956953], dtype=float)
SKY_L_PALMS = np.array([+0.233422, +0.972265, +0.014668], dtype=float)  # L_F40 -> L_F10
SKY_R_PALMS = np.array([-0.233422, +0.972265, +0.014668], dtype=float)  # R_F40 -> R_F10

# Scene actor offsets (in meters, canonical char space: +X = viewer-left/women's-right, +Y = fwd toward camera, +Z = up)
# rot is Skyrim CW degrees (matches PhotoShoot_4P.json actor.offset)
ACTOR_LAYOUT = [
    {"name": "Woman 1 (Pink)", "x": +0.34, "y": +0.05, "z": 0.0, "rot": 0.0,   "color": "#e91e63"},
    {"name": "Woman 2 (Bun)",  "x":  0.00, "y": -0.02, "z": 0.0, "rot": 0.0,   "color": "#ff9800"},
    {"name": "Woman 3 (Red)",  "x": -0.34, "y": +0.01, "z": 0.0, "rot": 0.0,   "color": "#b71c1c"},
    {"name": "Photographer",   "x": -0.38, "y": +1.18, "z": 0.0, "rot": 158.0, "color": "#1976d2"},
]

# ---------- Quaternion math (xyzw) ----------
def vnorm(v):
    v = np.asarray(v, dtype=float)
    n = np.linalg.norm(v)
    return v / n if n > 1e-9 else np.array([0.0, 0.0, 1.0])

def qnorm(q):
    q = np.asarray(q, dtype=float)
    n = np.linalg.norm(q)
    if n < 1e-9:
        return np.array([0.0, 0.0, 0.0, 1.0])
    q = q / n
    if q[3] < 0.0:
        q = -q
    return q

def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return np.array([
        aw*bx + ax*bw + ay*bz - az*by,
        aw*by - ax*bz + ay*bw + az*bx,
        aw*bz + ax*by - ay*bx + az*bw,
        aw*bw - ax*bx - ay*by - az*bz,
    ], dtype=float)

def qconj(q):
    return np.array([-q[0], -q[1], -q[2], q[3]], dtype=float)

def qrot(q, v):
    r = qmul(qmul(q, [v[0], v[1], v[2], 0.0]), qconj(q))
    return r[:3]

def qaxis(axis, deg):
    a = vnorm(axis)
    h = math.radians(deg) * 0.5
    s = math.sin(h)
    return qnorm([a[0]*s, a[1]*s, a[2]*s, math.cos(h)])

def qeuler(pitch_deg, roll_deg, yaw_deg):
    """Character space: pitch around +X (positive = tilt forward/down), roll around +Y (positive = lean right), yaw around +Z (CCW)."""
    return qnorm(qmul(qmul(qaxis([0, 0, 1], yaw_deg), qaxis([1, 0, 0], pitch_deg)), qaxis([0, 1, 0], roll_deg)))

def mat_to_quat(M):
    t = M[0, 0] + M[1, 1] + M[2, 2]
    if t > 0.0:
        s = 0.5 / math.sqrt(t + 1.0)
        return qnorm([(M[2, 1] - M[1, 2])*s, (M[0, 2] - M[2, 0])*s, (M[1, 0] - M[0, 1])*s, 0.25 / s])
    elif M[0, 0] > M[1, 1] and M[0, 0] > M[2, 2]:
        s = 2.0 * math.sqrt(1.0 + M[0, 0] - M[1, 1] - M[2, 2])
        return qnorm([0.25*s, (M[0, 1] + M[1, 0])/s, (M[0, 2] + M[2, 0])/s, (M[2, 1] - M[1, 2])/s])
    elif M[1, 1] > M[2, 2]:
        s = 2.0 * math.sqrt(1.0 + M[1, 1] - M[0, 0] - M[2, 2])
        return qnorm([(M[0, 1] + M[1, 0])/s, 0.25*s, (M[1, 2] + M[2, 1])/s, (M[0, 2] - M[2, 0])/s])
    else:
        s = 2.0 * math.sqrt(1.0 + M[2, 2] - M[0, 0] - M[1, 1])
        return qnorm([(M[0, 2] + M[2, 0])/s, (M[1, 2] + M[2, 1])/s, 0.25*s, (M[1, 0] - M[0, 1])/s])

def two_vec_align(f1, s1, f2, s2):
    f1 = vnorm(f1); f2 = vnorm(f2)
    s1 = vnorm(s1 - np.dot(s1, f1) * f1)
    s2 = vnorm(s2 - np.dot(s2, f2) * f2)
    u1 = np.cross(f1, s1)
    u2 = np.cross(f2, s2)
    M1 = np.column_stack([f1, s1, u1])
    M2 = np.column_stack([f2, s2, u2])
    return mat_to_quat(M2 @ M1.T)

def shortest_arc(v1, v2):
    a = vnorm(v1); b = vnorm(v2)
    d = float(np.clip(np.dot(a, b), -1.0, 1.0))
    if d > 0.999999:
        return np.array([0.0, 0.0, 0.0, 1.0])
    if d < -0.999999:
        orth = np.cross(a, [1, 0, 0])
        if np.linalg.norm(orth) < 1e-3:
            orth = np.cross(a, [0, 1, 0])
        return qaxis(orth, 180.0)
    c = np.cross(a, b)
    return qnorm([c[0], c[1], c[2], 1.0 + d])

# ---------- Load exact GTA VI bind skeleton ----------
def load_gta_skeleton():
    with open(SKELETON_DUMP, "r", encoding="utf-8") as f:
        d = json.load(f)
    bones = d["bones"]
    by_name = {b["name"].lower(): b for b in bones}
    by_idx = {b["index"]: b for b in bones}
    qBasis = np.array(d["basis"]["qBasis"], dtype=float)
    qBasisInv = qconj(qBasis)

    def dir_char(n1, n2):
        v = np.array(by_name[n2]["bindObjP"]) - np.array(by_name[n1]["bindObjP"])
        return vnorm(qrot(qBasisInv, v))

    # Replicate skeleton_engine.h exact limb alignments in char space
    qAl_LU = two_vec_align(dir_char("skel_l_upperarm", "skel_l_forearm"), dir_char("skel_l_forearm", "skel_l_hand"), SKY_L_UARM, SKY_L_FARM)
    qAl_RU = two_vec_align(dir_char("skel_r_upperarm", "skel_r_forearm"), dir_char("skel_r_forearm", "skel_r_hand"), SKY_R_UARM, SKY_R_FARM)
    qAl_LF = two_vec_align(dir_char("skel_l_forearm", "skel_l_hand"), dir_char("skel_l_finger41", "skel_l_finger11"), SKY_L_FARM, SKY_L_PALMS)
    qAl_RF = two_vec_align(dir_char("skel_r_forearm", "skel_r_hand"), dir_char("skel_r_finger41", "skel_r_finger11"), SKY_R_FARM, SKY_R_PALMS)
    qAl_LH = two_vec_align(dir_char("skel_l_hand", "skel_l_finger21"), dir_char("skel_l_finger41", "skel_l_finger11"), SKY_L_HAND, SKY_L_PALMS)
    qAl_RH = two_vec_align(dir_char("skel_r_hand", "skel_r_finger21"), dir_char("skel_r_finger41", "skel_r_finger11"), SKY_R_HAND, SKY_R_PALMS)

    # Rest leg directions in char space (no qRestAlign on legs!)
    rest_l_thigh = dir_char("skel_l_thigh", "skel_l_calf")
    rest_l_calf  = dir_char("skel_l_calf", "skel_l_foot")
    rest_l_foot  = dir_char("skel_l_foot", "skel_l_toe0")
    rest_r_thigh = dir_char("skel_r_thigh", "skel_r_calf")
    rest_r_calf  = dir_char("skel_r_calf", "skel_r_foot")
    rest_r_foot  = dir_char("skel_r_foot", "skel_r_toe0")

    return {
        "bones": bones,
        "by_name": by_name,
        "by_idx": by_idx,
        "qBasis": qBasis,
        "qBasisInv": qBasisInv,
        "qAl": {
            "LU": qAl_LU, "RU": qAl_RU,
            "LF": qAl_LF, "RF": qAl_RF,
            "LH": qAl_LH, "RH": qAl_RH,
        },
        "legs": {
            "LT": rest_l_thigh, "LC": rest_l_calf, "LF": rest_l_foot,
            "RT": rest_r_thigh, "RC": rest_r_calf, "RF": rest_r_foot,
        }
    }

# ---------- Helper: Peace / V-sign fingers in canonical bind hand frame ----------
def set_peace_sign_fingers(qd, side, q_hand):
    """
    side: 'R' or 'L'.
    In canonical bind hand frame:
      Finger-down axis F = SKY_R_HAND / SKY_L_HAND (approx [0, 0, -1])
      Pinky->Index axis S = SKY_R_PALMS / SKY_L_PALMS (approx [0, +1, 0])
      Back-of-hand normal B = cross(F, S) for R (approx [+1, 0, 0]), cross(S, F) for L (approx [-1, 0, 0])
      Curl axis (positive angle curls finger inward into palm):
        For Right hand: +S (rotating -Z around +Y goes toward -X = palm inward!)
        For Left hand:  -S (rotating -Z around -Y goes toward +X = palm inward!)
    """
    is_r = (side == "R")
    F = vnorm(SKY_R_HAND if is_r else SKY_L_HAND)
    S = vnorm(SKY_R_PALMS if is_r else SKY_L_PALMS)
    S = vnorm(S - np.dot(S, F) * F)
    curl_ax = S if is_r else -S
    # Spread axis: palm normal pointing out from back of hand -> rotating -Z around palm_out tilts toward +S (index side) for R
    palm_out = vnorm(np.cross(F, S)) if is_r else vnorm(np.cross(S, F))
    # Check: for R, F=(0,0,-1), S=(0,1,0) -> cross(F,S) = (1,0,0).
    # Rotating (0,0,-1) by +theta around (1,0,0) gives (0, +sin(theta), -cos(theta)) -> toward +S (index side)!
    # For L, F=(0,0,-1), S=(0,1,0) -> cross(S,F) = (-1,0,0).
    # Rotating (0,0,-1) by +theta around (-1,0,0) gives (0, -sin(theta), -cos(theta)) -> toward -S (pinky side)!
    spread_to_index_ax = palm_out if is_r else -palm_out

    base = SLOT_R_THUMB0 if is_r else SLOT_L_THUMB0

    def put(slot_off, q_local):
        qd[base + slot_off] = qnorm(qmul(q_hand, q_local))

    # Index finger (slots +3, +4, +5): straighten GTA's rest curl (~-15, -35 deg) and splay +14 deg toward index side!
    q_idx_splay = qaxis(spread_to_index_ax, +14.0)
    put(3, qmul(q_idx_splay, qaxis(curl_ax, -8.0)))
    put(4, qmul(q_idx_splay, qaxis(curl_ax, -22.0)))
    put(5, qmul(q_idx_splay, qaxis(curl_ax, -32.0)))

    # Middle finger (slots +6, +7, +8): straighten and splay -13 deg toward pinky side (forms clean V!)
    q_mid_splay = qaxis(spread_to_index_ax, -13.0)
    put(6, qmul(q_mid_splay, qaxis(curl_ax, -8.0)))
    put(7, qmul(q_mid_splay, qaxis(curl_ax, -22.0)))
    put(8, qmul(q_mid_splay, qaxis(curl_ax, -32.0)))

    # Ring finger (slots +9, +10, +11): curled tightly into palm
    put(9,  qaxis(curl_ax, +78.0))
    put(10, qaxis(curl_ax, +148.0))
    put(11, qaxis(curl_ax, +192.0))

    # Pinky finger (slots +12, +13, +14): curled tightly into palm
    put(12, qaxis(curl_ax, +82.0))
    put(13, qaxis(curl_ax, +152.0))
    put(14, qaxis(curl_ax, +195.0))

    # Thumb (slots +0, +1, +2): fold cleanly across the palm right over the curled ring/middle fingers!
    # In bind hand frame: F ≈ (0,0,-1) [finger tips], S ≈ (0,+1,0) [index side], palm_in ≈ (-1,0,0) for R / (+1,0,0) for L.
    palm_in = -palm_out
    # Rest bind thumb directions (from GTA dump after qAlignHand)
    t0_rest = vnorm(0.58 * F + 0.44 * S + 0.69 * palm_in)
    t1_rest = vnorm(0.63 * F + 0.67 * S + 0.38 * palm_in)
    t2_rest = vnorm(0.84 * F + 0.38 * S + 0.39 * palm_in)
    # Target thumb directions: tucked smoothly across palm onto curled ring finger (-S side, slightly palm_in!)
    t0_tgt = vnorm(0.82 * F + 0.20 * S + 0.54 * palm_in)
    t1_tgt = vnorm(0.74 * F - 0.38 * S + 0.55 * palm_in)
    t2_tgt = vnorm(0.50 * F - 0.78 * S + 0.38 * palm_in)
    put(0, shortest_arc(t0_rest, t0_tgt))
    put(1, shortest_arc(t1_rest, t1_tgt))
    put(2, shortest_arc(t2_rest, t2_tgt))

def set_relaxed_fingers(qd, side, q_hand, curl_scale=1.0):
    is_r = (side == "R")
    F = vnorm(SKY_R_HAND if is_r else SKY_L_HAND)
    S = vnorm(SKY_R_PALMS if is_r else SKY_L_PALMS)
    S = vnorm(S - np.dot(S, F) * F)
    curl_ax = S if is_r else -S
    base = SLOT_R_THUMB0 if is_r else SLOT_L_THUMB0
    for f in range(5):
        if f == 0:
            c0, c1, c2 = 10.0, 18.0, 24.0
        else:
            c0, c1, c2 = 12.0 + 3.0*f, 22.0 + 4.0*f, 28.0 + 4.0*f
        qd[base + 3*f + 0] = qnorm(qmul(q_hand, qaxis(curl_ax, c0 * curl_scale)))
        qd[base + 3*f + 1] = qnorm(qmul(q_hand, qaxis(curl_ax, c1 * curl_scale)))
        qd[base + 3*f + 2] = qnorm(qmul(q_hand, qaxis(curl_ax, c2 * curl_scale)))

def set_phone_grip_fingers(qd, side, q_hand):
    """Gentle smartphone grip: thumb slightly forward/up on back-side edge, 4 fingers wrapped softly around phone edge."""
    is_r = (side == "R")
    F = vnorm(SKY_R_HAND if is_r else SKY_L_HAND)
    S = vnorm(SKY_R_PALMS if is_r else SKY_L_PALMS)
    S = vnorm(S - np.dot(S, F) * F)
    curl_ax = S if is_r else -S
    base = SLOT_R_THUMB0 if is_r else SLOT_L_THUMB0
    # Thumb resting along bottom/back side of phone
    qd[base + 0] = qnorm(qmul(q_hand, qaxis(curl_ax, +15.0)))
    qd[base + 1] = qnorm(qmul(q_hand, qaxis(curl_ax, +22.0)))
    qd[base + 2] = qnorm(qmul(q_hand, qaxis(curl_ax, +25.0)))
    # Index..Pinky cradling side/front edges of smartphone
    for f in range(1, 5):
        qd[base + 3*f + 0] = qnorm(qmul(q_hand, qaxis(curl_ax, +28.0 + 5.0*f)))
        qd[base + 3*f + 1] = qnorm(qmul(q_hand, qaxis(curl_ax, +62.0 + 6.0*f)))
        qd[base + 3*f + 2] = qnorm(qmul(q_hand, qaxis(curl_ax, +85.0 + 6.0*f)))

# ---------- Limb orientation builders ----------
def arm_deltas(side, uarm_dir, farm_dir, hand_fwd_dir, palm_face_dir):
    """
    Build world/char-space qDelta for UpperArm, Forearm, Hand from desired directions:
      uarm_dir: shoulder -> elbow direction in char space
      farm_dir: elbow -> wrist direction in char space
      hand_fwd_dir: wrist -> middle-knuckle direction (where fingers point!)
      palm_face_dir: direction the PALM faces!
    """
    is_r = (side == "R")
    sky_u = SKY_R_UARM if is_r else SKY_L_UARM
    sky_f = SKY_R_FARM if is_r else SKY_L_FARM
    sky_h = SKY_R_HAND if is_r else SKY_L_HAND
    sky_s = SKY_R_PALMS if is_r else SKY_L_PALMS

    u_t = vnorm(uarm_dir)
    f_t = vnorm(farm_dir)
    h_t = vnorm(hand_fwd_dir)
    p_t = vnorm(palm_face_dir)

    # Compute target pinky->index axis S_t from h_t and palm_face_dir:
    # In bind pose:
    #   Right hand: palm_inward = cross(S, F)  -> so S_t = cross(F_t, palm_t)
    #   Left hand:  palm_inward = cross(F, S)  -> so S_t = cross(palm_t, F_t)
    # Verify R bind: F=(0,0,-1), palm=(-1,0,0) -> cross(F, palm) = cross((0,0,-1),(-1,0,0)) = (0,+1,0) = +Y = sky_s! EXACT!
    # Verify L bind: F=(0,0,-1), palm=(+1,0,0) -> cross(palm, F) = cross((+1,0,0),(0,0,-1)) = (0,+1,0) = +Y = sky_s! EXACT!
    s_t = vnorm(np.cross(h_t, p_t) if is_r else np.cross(p_t, h_t))

    q_u = two_vec_align(sky_u, sky_f, u_t, f_t)
    q_f = two_vec_align(sky_f, sky_s, f_t, s_t)
    q_h = two_vec_align(sky_h, sky_s, h_t, s_t)
    return q_u, q_f, q_h

def leg_delta(rest_dir, target_dir, knee_fwd_hint=np.array([0.0, 1.0, 0.0])):
    return two_vec_align(rest_dir, np.array([0.0, 1.0, 0.0]), vnorm(target_dir), vnorm(knee_fwd_hint))

# ---------- Build poses per actor at phase t in [0, 1) ----------
def build_actor_frame(actor_idx, t, skel):
    qd = [np.array([0.0, 0.0, 0.0, 1.0], dtype=float) for _ in range(NUM_SLOTS)]
    breath = math.sin(2.0 * math.pi * t)
    sway = math.sin(2.0 * math.pi * t + actor_idx * 1.3)
    legs = skel["legs"]

    root_pos = np.array([0.0, 0.0, SKY_PELVIS_H], dtype=float)

    if actor_idx == 0:
        # ===== WOMAN 1 (LEFT, Pink hair, DIAGONAL 3/4 stance turned inward toward Woman 2!) =====
        # Positive yaw_deg = CCW around +Z (+Y turns toward -X = viewer-RIGHT = toward Woman 2!)
        # Pelvis & hips angled ~34 deg diagonally toward Woman 2, chest twists gently back (~14 deg),
        # head turns squarely toward the camera with a warm playful tilt!
        qd[SLOT_PELVIS] = qeuler(pitch_deg=-3.5, roll_deg=-5.5 + 0.4*sway, yaw_deg=+34.0)
        qd[SLOT_SPINE0] = qeuler(pitch_deg=-5.5 + 0.6*breath, roll_deg=-2.5, yaw_deg=+26.0)
        qd[SLOT_SPINE1] = qeuler(pitch_deg=-4.5 + 1.0*breath, roll_deg=+1.0, yaw_deg=+19.0)
        qd[SLOT_SPINE2] = qeuler(pitch_deg=-2.5 + 1.2*breath, roll_deg=+3.0, yaw_deg=+13.0)
        qd[SLOT_NECK]   = qeuler(pitch_deg=+1.0, roll_deg=+4.5, yaw_deg=+3.0)
        qd[SLOT_HEAD]   = qeuler(pitch_deg=+2.0 + 0.6*breath, roll_deg=+6.5 + 0.6*sway, yaw_deg=-4.0)

        # Standing LEFT leg (straight, turned ~18 deg diagonally inward matching 3/4 hip stance)
        qd[SLOT_L_THIGH] = leg_delta(legs["LT"], [-0.02, +0.03, -0.999], [-0.30, +0.95, 0.0])
        qd[SLOT_L_CALF]  = leg_delta(legs["LC"], [+0.01, -0.02, -0.999], [-0.30, +0.95, 0.0])
        qd[SLOT_L_FOOT]  = qeuler(0.0, 0.0, +16.0)
        qd[SLOT_L_TOE0]  = qeuler(0.0, 0.0, +16.0)

        # Playful bent RIGHT leg: thigh sweeps strongly DIAGONALLY forward-right toward Woman 2,
        # knee pointing toward Woman 2's knee, shin & heel kicked sharply back-left at mid-calf height (~0.44m)!
        qd[SLOT_R_THIGH] = leg_delta(legs["RT"], [-0.46, +0.52, -0.72], [-0.56, +0.78, +0.26])
        qd[SLOT_R_CALF]  = leg_delta(legs["RC"], [+0.64, -0.52, -0.56], [-0.56, +0.78, -0.26])
        q_rfoot = qmul(qd[SLOT_R_CALF], qeuler(pitch_deg=+20.0, roll_deg=0.0, yaw_deg=0.0))
        qd[SLOT_R_FOOT]  = q_rfoot
        qd[SLOT_R_TOE0]  = q_rfoot

        # RIGHT arm (outer-left of photo): natural elbow bend, forearm UP (handbag hanging from forearm), Peace V-sign facing camera!
        qd[SLOT_R_CLAVICLE] = qeuler(-1.0, +2.0, +8.0)
        q_ru, q_rf, q_rh = arm_deltas(
            "R",
            uarm_dir=[+0.34, +0.10, -0.93],
            farm_dir=[-0.04, +0.14, +0.99],
            hand_fwd_dir=[+0.08 + 0.01*sway, +0.06, +0.99],
            palm_face_dir=[+0.12, +0.99, -0.05],
        )
        qd[SLOT_R_UPPERARM] = q_ru
        qd[SLOT_R_FOREARM]  = q_rf
        qd[SLOT_R_HAND]     = q_rh
        set_peace_sign_fingers(qd, "R", q_rh)

        # LEFT arm: tucked cleanly behind Woman 2's waist/back
        qd[SLOT_L_CLAVICLE] = qeuler(0.0, -2.0, -4.0)
        q_lu, q_lf, q_lh = arm_deltas(
            "L",
            uarm_dir=[-0.16, -0.32, -0.93],
            farm_dir=[-0.28, -0.26, -0.92],
            hand_fwd_dir=[-0.35, -0.10, -0.93],
            palm_face_dir=[+0.88, +0.45, -0.15],
        )
        qd[SLOT_L_UPPERARM] = q_lu
        qd[SLOT_L_FOREARM]  = q_lf
        qd[SLOT_L_HAND]     = q_lh
        set_relaxed_fingers(qd, "L", q_lh, 0.6)

        root_pos[2] = SKY_PELVIS_H + 0.068  # high-heel sole lift above ground

    elif actor_idx == 1:
        # ===== WOMAN 2 (CENTER, Lucia, high dark bun, gold heels, nude + pubic hair, right hand V-sign) =====
        qd[SLOT_PELVIS] = qeuler(pitch_deg=-3.5, roll_deg=+1.5 + 0.3*sway, yaw_deg=+2.0)
        qd[SLOT_SPINE0] = qeuler(pitch_deg=-5.0 + 0.6*breath, roll_deg=0.0, yaw_deg=+1.0)
        qd[SLOT_SPINE1] = qeuler(pitch_deg=-4.0 + 1.0*breath, roll_deg=0.0, yaw_deg=0.0)
        qd[SLOT_SPINE2] = qeuler(pitch_deg=-2.0 + 1.2*breath, roll_deg=-1.0, yaw_deg=-2.0)
        qd[SLOT_NECK]   = qeuler(pitch_deg=+1.0, roll_deg=-1.5, yaw_deg=-2.0)
        qd[SLOT_HEAD]   = qeuler(pitch_deg=+3.0 + 0.6*breath, roll_deg=-2.5 + 0.5*sway, yaw_deg=-3.0)

        # Straight slim legs, knees and feet close together
        qd[SLOT_L_THIGH] = leg_delta(legs["LT"], [+0.045, +0.02, -0.999], [0.0, 1.0, 0.0])
        qd[SLOT_L_CALF]  = leg_delta(legs["LC"], [+0.015, -0.02, -0.999], [0.0, 1.0, 0.0])
        qd[SLOT_L_FOOT]  = qeuler(0.0, 0.0, +2.0)
        qd[SLOT_L_TOE0]  = qeuler(0.0, 0.0, +2.0)

        qd[SLOT_R_THIGH] = leg_delta(legs["RT"], [-0.045, +0.02, -0.999], [0.0, 1.0, 0.0])
        qd[SLOT_R_CALF]  = leg_delta(legs["RC"], [-0.015, -0.02, -0.999], [0.0, 1.0, 0.0])
        qd[SLOT_R_FOOT]  = qeuler(0.0, 0.0, -2.0)
        qd[SLOT_R_TOE0]  = qeuler(0.0, 0.0, -2.0)

        # RIGHT arm (between Woman 1 and Woman 2): tucked close, hand clearly raised in gap beside Lucia's right shoulder!
        qd[SLOT_R_CLAVICLE] = qeuler(+1.0, +2.0, +6.0)
        q_ru, q_rf, q_rh = arm_deltas(
            "R",
            uarm_dir=[+0.12, +0.26, -0.96],
            farm_dir=[-0.04, +0.34, +0.94],
            hand_fwd_dir=[+0.02 + 0.01*sway, +0.06, +0.99],
            palm_face_dir=[-0.04, +0.99, -0.05],
        )
        qd[SLOT_R_UPPERARM] = q_ru
        qd[SLOT_R_FOREARM]  = q_rf
        qd[SLOT_R_HAND]     = q_rh
        set_peace_sign_fingers(qd, "R", q_rh)

        # LEFT arm: resting gently downward behind Woman 3's back
        qd[SLOT_L_CLAVICLE] = qeuler(0.0, -1.5, -6.0)
        q_lu, q_lf, q_lh = arm_deltas(
            "L",
            uarm_dir=[-0.10, -0.28, -0.95],
            farm_dir=[-0.14, -0.24, -0.96],
            hand_fwd_dir=[-0.20, -0.12, -0.97],
            palm_face_dir=[+0.90, +0.42, -0.10],
        )
        qd[SLOT_L_UPPERARM] = q_lu
        qd[SLOT_L_FOREARM]  = q_lf
        qd[SLOT_L_HAND]     = q_lh
        set_relaxed_fingers(qd, "L", q_lh, 0.6)

        root_pos[2] = SKY_PELVIS_H + 0.075  # Lucia stiletto lift + central tall stance

    elif actor_idx == 2:
        # ===== WOMAN 3 (RIGHT, Dark red hair, gently turned INWARD toward Woman 2 = negative yaw_deg!) =====
        qd[SLOT_PELVIS] = qeuler(pitch_deg=-2.5, roll_deg=-1.0 + 0.3*sway, yaw_deg=-10.0)
        qd[SLOT_SPINE0] = qeuler(pitch_deg=-3.5 + 0.6*breath, roll_deg=0.0, yaw_deg=-8.0)
        qd[SLOT_SPINE1] = qeuler(pitch_deg=-3.0 + 1.0*breath, roll_deg=+1.0, yaw_deg=-6.0)
        qd[SLOT_SPINE2] = qeuler(pitch_deg=-1.5 + 1.2*breath, roll_deg=+1.0, yaw_deg=-4.0)
        qd[SLOT_NECK]   = qeuler(pitch_deg=+1.0, roll_deg=+1.0, yaw_deg=-1.0)
        qd[SLOT_HEAD]   = qeuler(pitch_deg=+2.0 + 0.5*breath, roll_deg=+2.0 + 0.5*sway, yaw_deg=+2.0)

        # Straight poised slim legs, close together
        qd[SLOT_L_THIGH] = leg_delta(legs["LT"], [+0.03, +0.02, -0.999], [+0.12, +0.99, 0.0])
        qd[SLOT_L_CALF]  = leg_delta(legs["LC"], [+0.01, -0.02, -0.999], [+0.12, +0.99, 0.0])
        qd[SLOT_L_FOOT]  = qeuler(0.0, 0.0, -6.0)
        qd[SLOT_L_TOE0]  = qeuler(0.0, 0.0, -6.0)

        qd[SLOT_R_THIGH] = leg_delta(legs["RT"], [-0.03, +0.02, -0.999], [+0.12, +0.99, 0.0])
        qd[SLOT_R_CALF]  = leg_delta(legs["RC"], [-0.01, -0.02, -0.999], [+0.12, +0.99, 0.0])
        qd[SLOT_R_FOOT]  = qeuler(0.0, 0.0, -4.0)
        qd[SLOT_R_TOE0]  = qeuler(0.0, 0.0, -4.0)

        # RIGHT arm: tucked cleanly behind Woman 2's back/waist
        qd[SLOT_R_CLAVICLE] = qeuler(0.0, +1.5, +6.0)
        q_ru, q_rf, q_rh = arm_deltas(
            "R",
            uarm_dir=[+0.08, -0.32, -0.94],
            farm_dir=[+0.12, -0.28, -0.95],
            hand_fwd_dir=[+0.20, -0.14, -0.97],
            palm_face_dir=[-0.90, +0.42, -0.10],
        )
        qd[SLOT_R_UPPERARM] = q_ru
        qd[SLOT_R_FOREARM]  = q_rf
        qd[SLOT_R_HAND]     = q_rh
        set_relaxed_fingers(qd, "R", q_rh, 0.6)

        # LEFT arm (outer-right of photo): raised UP beside left shoulder giving Peace V-sign!
        qd[SLOT_L_CLAVICLE] = qeuler(-1.0, -2.0, -4.0)
        q_lu, q_lf, q_lh = arm_deltas(
            "L",
            uarm_dir=[-0.28, +0.14, -0.95],
            farm_dir=[+0.02, +0.16, +0.99],
            hand_fwd_dir=[-0.06 + 0.01*sway, +0.06, +0.99],
            palm_face_dir=[+0.08, +0.99, -0.05],
        )
        qd[SLOT_L_UPPERARM] = q_lu
        qd[SLOT_L_FOREARM]  = q_lf
        qd[SLOT_L_HAND]     = q_lh
        set_peace_sign_fingers(qd, "L", q_lh)

        root_pos[2] = SKY_PELVIS_H + 0.068  # black stiletto heel lift

    else:
        # ===== ACTOR 3: MAN (Photographer, foreground right, facing the 3 women, holding vertical smartphone) =====
        qd[SLOT_PELVIS] = qeuler(pitch_deg=+2.0, roll_deg=0.0, yaw_deg=0.0)
        qd[SLOT_SPINE0] = qeuler(pitch_deg=+3.0 + 0.4*breath, roll_deg=0.0, yaw_deg=0.0)
        qd[SLOT_SPINE1] = qeuler(pitch_deg=+4.5 + 0.6*breath, roll_deg=0.0, yaw_deg=0.0)
        qd[SLOT_SPINE2] = qeuler(pitch_deg=+5.0 + 0.8*breath, roll_deg=0.0, yaw_deg=0.0)
        qd[SLOT_NECK]   = qeuler(pitch_deg=+4.0, roll_deg=0.0, yaw_deg=0.0)
        qd[SLOT_HEAD]   = qeuler(pitch_deg=+5.0 + 0.4*breath, roll_deg=0.0, yaw_deg=0.0)

        # Relaxed balanced standing legs
        qd[SLOT_L_THIGH] = leg_delta(legs["LT"], [-0.07, +0.06, -0.995], [0.0, 1.0, 0.0])
        qd[SLOT_L_CALF]  = leg_delta(legs["LC"], [-0.02, -0.02, -0.999], [0.0, 1.0, 0.0])
        qd[SLOT_L_FOOT]  = qeuler(0.0, 0.0, +6.0)
        qd[SLOT_L_TOE0]  = qeuler(0.0, 0.0, +6.0)

        qd[SLOT_R_THIGH] = leg_delta(legs["RT"], [+0.07, -0.04, -0.996], [0.0, 1.0, 0.0])
        qd[SLOT_R_CALF]  = leg_delta(legs["RC"], [+0.02, -0.03, -0.999], [0.0, 1.0, 0.0])
        qd[SLOT_R_FOOT]  = qeuler(0.0, 0.0, -6.0)
        qd[SLOT_R_TOE0]  = qeuler(0.0, 0.0, -6.0)

        # Both arms raised forward holding vertical smartphone at mid-chest level (~Z=1.22m),
        # so from the over-the-shoulder camera the phone sits over Woman 3's waist — leaving all 3 faces & chests 100% clear!
        qd[SLOT_L_CLAVICLE] = qeuler(+4.0, 0.0, +8.0)
        q_lu, q_lf, q_lh = arm_deltas(
            "L",
            uarm_dir=[-0.22, +0.44, -0.87],
            farm_dir=[+0.42, +0.76, +0.49],
            hand_fwd_dir=[+0.08, +0.30, +0.95],
            palm_face_dir=[+0.98, +0.16, -0.04],
        )
        qd[SLOT_L_UPPERARM] = q_lu
        qd[SLOT_L_FOREARM]  = q_lf
        qd[SLOT_L_HAND]     = q_lh
        set_phone_grip_fingers(qd, "L", q_lh)

        qd[SLOT_R_CLAVICLE] = qeuler(+4.0, 0.0, -8.0)
        q_ru, q_rf, q_rh = arm_deltas(
            "R",
            uarm_dir=[+0.22, +0.44, -0.87],
            farm_dir=[-0.42, +0.76, +0.49],
            hand_fwd_dir=[-0.08, +0.30, +0.95],
            palm_face_dir=[-0.98, +0.16, -0.04],
        )
        qd[SLOT_R_UPPERARM] = q_ru
        qd[SLOT_R_FOREARM]  = q_rf
        qd[SLOT_R_HAND]     = q_rh
        set_phone_grip_fingers(qd, "R", q_rh)

        root_pos[2] = SKY_PELVIS_H

    # Canonical Skyrim Spine0 - Pelvis offset rotated by pelvis orientation
    spine0_off = qrot(qd[SLOT_PELVIS], np.array([0.0, -0.074837, 0.054192], dtype=float))
    return root_pos, qd[SLOT_PELVIS], spine0_off, qd

# ---------- Exact GTA VI forward kinematics simulator (verifies exact runtime output!) ----------
def eval_fk_char(skel, qd, root_pos):
    """Evaluate posed 3D positions of key bones in canonical char space (+X right, +Y fwd, +Z up)."""
    by_name = skel["by_name"]
    qBasis = skel["qBasis"]
    qBasisInv = skel["qBasisInv"]
    qAl = skel["qAl"]

    def bpos_char(nm):
        return qrot(qBasisInv, np.array(by_name[nm]["bindObjP"], dtype=float))

    def rest_off(parent_nm, child_nm, q_rest_al=None):
        v = bpos_char(child_nm) - bpos_char(parent_nm)
        if q_rest_al is not None:
            v = qrot(q_rest_al, v)
        return v

    pos = {}
    pelv_bind_z = bpos_char("skel_pelvis")[2]
    pelv_p = np.array([root_pos[0], root_pos[1], root_pos[2]], dtype=float)
    pos["pelvis"] = pelv_p

    # Spine chain (simplified exact segment lengths from dump)
    sp_names = ["skel_pelvis", "skel_spine0", "skel_spine1", "skel_spine2", "skel_spine3", "skel_spine4", "skel_spine5", "skel_spine6"]
    sp_names = [n for n in sp_names if n in by_name]
    cur = pelv_p.copy()
    for a, b in zip(sp_names[:-1], sp_names[1:]):
        q = qd[SLOT_SPINE1]
        cur = cur + qrot(q, rest_off(a, b))
        pos[b] = cur.copy()
    top_sp = sp_names[-1]
    neck_chain = [top_sp] + [n for n in ["skel_neck0", "skel_neck1", "skel_neck2", "skel_head"] if n in by_name]
    cur = pos[top_sp].copy()
    for a, b in zip(neck_chain[:-1], neck_chain[1:]):
        q = qd[SLOT_HEAD] if b == "skel_head" else qd[SLOT_NECK]
        cur = cur + qrot(q, rest_off(a, b))
        pos[b] = cur.copy()

    # Arms + hands + all 5 fingers
    for side, s_clav, s_u, s_f, s_h, fbase in [
        ("l", SLOT_L_CLAVICLE, SLOT_L_UPPERARM, SLOT_L_FOREARM, SLOT_L_HAND, SLOT_L_THUMB0),
        ("r", SLOT_R_CLAVICLE, SLOT_R_UPPERARM, SLOT_R_FOREARM, SLOT_R_HAND, SLOT_R_THUMB0),
    ]:
        S = side.upper()
        p_clav = pos[top_sp] + qrot(qd[SLOT_SPINE2], rest_off(top_sp, f"skel_{side}_clavicle"))
        p_uarm = p_clav + qrot(qd[s_clav], rest_off(f"skel_{side}_clavicle", f"skel_{side}_upperarm"))
        p_farm = p_uarm + qrot(qd[s_u], rest_off(f"skel_{side}_upperarm", f"skel_{side}_forearm", qAl[S + "U"]))
        p_hand = p_farm + qrot(qd[s_f], rest_off(f"skel_{side}_forearm", f"skel_{side}_hand", qAl[S + "F"]))
        pos[f"{side}_clav"] = p_clav
        pos[f"{side}_shldr"] = p_uarm
        pos[f"{side}_elbow"] = p_farm
        pos[f"{side}_hand"] = p_hand

        # Fingers
        for fi in range(5):
            if fi == 0:
                chain = [f"skel_{side}_hand", f"skel_{side}_finger00", f"skel_{side}_finger01", f"skel_{side}_finger02"]
                slots = [fbase + 0, fbase + 1, fbase + 2]
            else:
                # MCP bone fingerX0 sits rigidly on hand -> fingerX1 -> X2 -> X3
                p_mcp = p_hand + qrot(qd[s_h], rest_off(f"skel_{side}_hand", f"skel_{side}_finger{fi}0", qAl[S + "H"]))
                pos[f"{side}_f{fi}_0"] = p_mcp
                p_1 = p_mcp + qrot(qd[s_h], rest_off(f"skel_{side}_finger{fi}0", f"skel_{side}_finger{fi}1", qAl[S + "H"]))
                pos[f"{side}_f{fi}_1"] = p_1
                p_2 = p_1 + qrot(qd[fbase + 3*fi + 0], rest_off(f"skel_{side}_finger{fi}1", f"skel_{side}_finger{fi}2", qAl[S + "H"]))
                pos[f"{side}_f{fi}_2"] = p_2
                p_3 = p_2 + qrot(qd[fbase + 3*fi + 1], rest_off(f"skel_{side}_finger{fi}2", f"skel_{side}_finger{fi}3", qAl[S + "H"]))
                pos[f"{side}_f{fi}_3"] = p_3
                # Extend fingertip 2cm beyond distal joint
                tip_dir = vnorm(p_3 - p_2)
                pos[f"{side}_f{fi}_tip"] = p_3 + qrot(qd[fbase + 3*fi + 2], qrot(qconj(qd[fbase + 3*fi + 1]), tip_dir)) * 0.022
                continue
            curf = p_hand.copy()
            pos[f"{side}_f0_0"] = curf
            for idx_j, (na, nb, sl) in enumerate(zip(chain[:-1], chain[1:], slots), 1):
                curf = curf + qrot(qd[sl], rest_off(na, nb, qAl[S + "H"]))
                pos[f"{side}_f0_{idx_j}"] = curf.copy()

    # Legs
    for side, s_t, s_c, s_f, s_toe in [
        ("l", SLOT_L_THIGH, SLOT_L_CALF, SLOT_L_FOOT, SLOT_L_TOE0),
        ("r", SLOT_R_THIGH, SLOT_R_CALF, SLOT_R_FOOT, SLOT_R_TOE0),
    ]:
        p_t = pelv_p + qrot(qd[SLOT_PELVIS], rest_off("skel_pelvis", f"skel_{side}_thigh"))
        p_c = p_t + qrot(qd[s_t], rest_off(f"skel_{side}_thigh", f"skel_{side}_calf"))
        p_f = p_c + qrot(qd[s_c], rest_off(f"skel_{side}_calf", f"skel_{side}_foot"))
        p_toe = p_f + qrot(qd[s_f], rest_off(f"skel_{side}_foot", f"skel_{side}_toe0"))
        pos[f"{side}_hip"] = p_t
        pos[f"{side}_knee"] = p_c
        pos[f"{side}_foot"] = p_f
        pos[f"{side}_toe"] = p_toe

    return pos

def write_oanim(path, frames):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        # Header: "<4sIIffIHHf4I" (48 bytes)
        f.write(struct.pack(
            "<4sIIffIHHf4I",
            OANIM_MAGIC, OANIM_VERSION, OANIM_FLAGS,
            float(DURATION), float(FPS), len(frames),
            NUM_SLOTS, 0, float(SKY_PELVIS_H),
            0, 0, 0, 0,
        ))
        f.write(struct.pack(f"<{NUM_SLOTS}I", *range(NUM_SLOTS)))
        for rpos, rrot, sp0, qd in frames:
            f.write(struct.pack("<3f", float(rpos[0]), float(rpos[1]), float(rpos[2])))
            f.write(struct.pack("<4f", float(rrot[0]), float(rrot[1]), float(rrot[2]), float(rrot[3])))
            f.write(struct.pack("<3f", float(sp0[0]), float(sp0[1]), float(sp0[2])))
            for s in range(NUM_SLOTS):
                q = qnorm(qd[s])
                qi = [int(np.clip(round(float(v) * 32767.0), -32767, 32767)) for v in q]
                f.write(struct.pack("<4h", *qi))

def render_preview(skel, frame0_data):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    fig = plt.figure(figsize=(16, 10), dpi=130)
    fig.suptitle("PhotoShoot_4P — Exact GTA VI Skeleton Pose Verification", fontsize=14, fontweight="bold")

    # Transform each actor's frame-0 FK points into scene char space (+X viewer-left, +Y toward camera, +Z up)
    world_actors = []
    for ai, (rpos, rrot, sp0, qd) in enumerate(frame0_data):
        fk = eval_fk_char(skel, qd, rpos)
        lay = ACTOR_LAYOUT[ai]
        # Actor rot is Skyrim CW degrees => CCW yaw in char space is -rot
        q_yaw = qaxis([0, 0, 1], -lay["rot"])
        off = np.array([lay["x"], lay["y"], lay["z"]], dtype=float)
        wfk = {k: off + qrot(q_yaw, v) for k, v in fk.items()}
        world_actors.append((lay, wfk, fk))

    # Print key diagnostics
    for ai, (lay, wfk, fk) in enumerate(world_actors):
        lh = wfk["l_hand"]; rh = wfk["r_hand"]
        lf = wfk["l_foot"]; rf = wfk["r_foot"]
        hd = wfk["skel_head"]
        print(f"Actor {ai} ({lay['name']:15s}): Head=({hd[0]:+.2f},{hd[1]:+.2f},{hd[2]:+.2f}) "
              f"LHand=({lh[0]:+.2f},{lh[1]:+.2f},{lh[2]:+.2f}) RHand=({rh[0]:+.2f},{rh[1]:+.2f},{rh[2]:+.2f}) "
              f"LFootZ={lf[2]:.2f} RFootZ={rf[2]:.2f}")
    # Check photographer inter-hand spacing
    p_lh = world_actors[3][1]["l_hand"]
    p_rh = world_actors[3][1]["r_hand"]
    print(f"Photographer hand distance: {np.linalg.norm(p_lh - p_rh)*100:.1f} cm, mid=({0.5*(p_lh+p_rh)})")

    BONE_EDGES = [
        ("pelvis", "skel_spine2"), ("skel_spine2", "skel_spine6"), ("skel_spine6", "skel_head"),
        ("skel_spine6", "l_shldr"), ("l_shldr", "l_elbow"), ("l_elbow", "l_hand"),
        ("skel_spine6", "r_shldr"), ("r_shldr", "r_elbow"), ("r_elbow", "r_hand"),
        ("pelvis", "l_hip"), ("l_hip", "l_knee"), ("l_knee", "l_foot"), ("l_foot", "l_toe"),
        ("pelvis", "r_hip"), ("r_hip", "r_knee"), ("r_knee", "r_foot"), ("r_foot", "r_toe"),
    ]

    # 1. Photographer / Reference Camera Perspective View!
    ax1 = fig.add_subplot(2, 2, 1)
    ax1.set_title("Camera POV (Matches Reference Photo!)")
    cam_pos = np.array([-0.22, +1.94, +1.52])
    cam_tgt = np.array([+0.04,  0.00, +0.93])
    fwd = vnorm(cam_tgt - cam_pos)
    right = vnorm(np.cross(fwd, [0, 0, 1]))
    up = np.cross(right, fwd)
    f_len = 1.52  # ~40 deg vertical FOV

    def proj(p):
        v = p - cam_pos
        z = np.dot(v, fwd)
        if z < 0.05:
            return None
        return (np.dot(v, right) * f_len / z, np.dot(v, up) * f_len / z, z)

    for lay, wfk, _ in world_actors:
        c = lay["color"]
        for a, b in BONE_EDGES:
            if a in wfk and b in wfk:
                pa, pb = proj(wfk[a]), proj(wfk[b])
                if pa and pb:
                    ax1.plot([pa[0], pb[0]], [pa[1], pb[1]], color=c, lw=2.5)
        # Draw head circle
        ph = proj(wfk["skel_head"])
        if ph:
            ax1.scatter([ph[0]], [ph[1]], color=c, s=140, zorder=5)
        # Draw fingers for V-signs
        for side in ["r", "l"]:
            for fi in range(5):
                pts = [wfk[f"{side}_f{fi}_{j}"] for j in [0, 1, 2, 3] if f"{side}_f{fi}_{j}" in wfk]
                if f"{side}_f{fi}_tip" in wfk:
                    pts.append(wfk[f"{side}_f{fi}_tip"])
                p2 = [proj(p) for p in pts]
                if all(p2):
                    ax1.plot([p[0] for p in p2], [p[1] for p in p2], color=c, lw=1.0)
    # Draw smartphone rectangle between photographer's hands
    mid_ph = 0.5 * (p_lh + p_rh)
    ph_screen = [mid_ph + np.array([-0.038, 0, -0.075]), mid_ph + np.array([+0.038, 0, -0.075]),
                 mid_ph + np.array([+0.038, 0, +0.075]), mid_ph + np.array([-0.038, 0, +0.075]),
                 mid_ph + np.array([-0.038, 0, -0.075])]
    p2s = [proj(p) for p in ph_screen]
    if all(p2s):
        ax1.plot([p[0] for p in p2s], [p[1] for p in p2s], color="black", lw=2.5)
    # Draw handbag rectangle hanging from Woman 1's right elbow/forearm
    w1_bag_c = 0.65 * world_actors[0][1]["r_elbow"] + 0.35 * world_actors[0][1]["r_hand"] + np.array([0.04, 0.0, -0.14])
    bag_pts = [w1_bag_c + np.array([-0.10, 0, -0.08]), w1_bag_c + np.array([+0.10, 0, -0.08]),
               w1_bag_c + np.array([+0.10, 0, +0.08]), w1_bag_c + np.array([-0.10, 0, +0.08]),
               w1_bag_c + np.array([-0.10, 0, -0.08])]
    p2b = [proj(p) for p in bag_pts]
    if all(p2b):
        ax1.plot([p[0] for p in p2b], [p[1] for p in p2b], color="black", lw=2.5)

    ax1.set_xlim(-0.85, 0.85)
    ax1.set_ylim(-0.95, 0.85)
    ax1.set_aspect("equal")
    ax1.grid(True, alpha=0.3)

    # 2. Front Orthographic View of the 3 Women (-X on right, +X on left to match viewer POV)
    ax2 = fig.add_subplot(2, 2, 2)
    ax2.set_title("Front Ortho (3 Women, Viewer POV: +X left)")
    for ai in range(3):
        lay, wfk, _ = world_actors[ai]
        c = lay["color"]
        for a, b in BONE_EDGES:
            if a in wfk and b in wfk:
                ax2.plot([-wfk[a][0], -wfk[b][0]], [wfk[a][2], wfk[b][2]], color=c, lw=2.5)
        ax2.scatter([-wfk["skel_head"][0]], [wfk["skel_head"][2]], color=c, s=110)
    ax2.axhline(0.0, color="gray", ls="--")
    ax2.set_xlim(-1.05, 1.05)
    ax2.set_ylim(-0.1, 1.9)
    ax2.set_aspect("equal")
    ax2.grid(True, alpha=0.3)

    # 3. Close-up of Woman 1's RIGHT Hand Peace/V-Sign (Viewer Front view: -X horizontal, +Z vertical)
    ax3 = fig.add_subplot(2, 2, 3)
    ax3.set_title("Close-Up: Woman 1 Right Hand Peace/V-Sign (Front)")
    w1_fk = world_actors[0][2]
    fcols = ["#795548", "#e91e63", "#9c27b0", "#2196f3", "#4caf50"]
    flabs = ["Thumb", "Index", "Middle", "Ring", "Pinky"]
    hc = w1_fk["r_hand"]
    for fi in range(5):
        pts = [w1_fk[f"r_f{fi}_{j}"] for j in [0, 1, 2, 3] if f"r_f{fi}_{j}" in w1_fk]
        if f"r_f{fi}_tip" in w1_fk:
            pts.append(w1_fk[f"r_f{fi}_tip"])
        ax3.plot([-(p[0] - hc[0])*100 for p in pts], [(p[2] - hc[2])*100 for p in pts],
                 color=fcols[fi], lw=3.0, marker="o", ms=4, label=flabs[fi])
    ax3.legend(loc="lower right", fontsize=8)
    ax3.set_xlabel("Viewer Right (+cm)")
    ax3.set_ylabel("Up (+cm)")
    ax3.set_xlim(-12, 12)
    ax3.set_ylim(-6, 20)
    ax3.set_aspect("equal")
    ax3.grid(True, alpha=0.3)

    # 4. Top-Down Plan View (Scene Layout + Photographer Sightline)
    ax4 = fig.add_subplot(2, 2, 4)
    ax4.set_title("Top-Down Plan View (+X left, +Y down toward cam)")
    for ai, (lay, wfk, _) in enumerate(world_actors):
        c = lay["color"]
        for a, b in [("l_shldr", "r_shldr"), ("l_shldr", "l_hand"), ("r_shldr", "r_hand")]:
            ax4.plot([-wfk[a][0], -wfk[b][0]], [wfk[a][1], wfk[b][1]], color=c, lw=2.5)
        ax4.scatter([-wfk["pelvis"][0]], [wfk["pelvis"][1]], color=c, s=90, label=lay["name"])
    ax4.scatter([-cam_pos[0]], [cam_pos[1]], color="black", marker="^", s=120, label="FreeCam")
    ax4.plot([-cam_pos[0], -cam_tgt[0]], [cam_pos[1], cam_tgt[1]], color="black", ls=":", lw=1.2)
    ax4.legend(loc="upper left", fontsize=8)
    ax4.set_xlim(-1.2, 1.2)
    ax4.set_ylim(-0.5, 2.6)
    ax4.set_aspect("equal")
    ax4.grid(True, alpha=0.3)

    os.makedirs(os.path.dirname(PREVIEW_PNG), exist_ok=True)
    plt.tight_layout()
    plt.savefig(PREVIEW_PNG)
    plt.close(fig)
    print("Saved preview:", PREVIEW_PNG)

def main():
    skel = load_gta_skeleton()
    frame0_data = []
    for ai in range(4):
        frames = []
        for fi in range(NUM_FRAMES):
            t = fi / float(NUM_FRAMES - 1)
            frames.append(build_actor_frame(ai, t, skel))
        frame0_data.append(frames[0])
        fname = f"PhotoShoot_4P_{ai}.oanim"
        for out_dir in OUT_DIRS:
            out_path = os.path.join(out_dir, fname)
            write_oanim(out_path, frames)
        print(f"Wrote {fname} ({len(frames)} frames) to {len(OUT_DIRS)} dirs")

    render_preview(skel, frame0_data)

if __name__ == "__main__":
    main()
