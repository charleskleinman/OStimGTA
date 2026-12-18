#!/usr/bin/env python3
"""
Bakes who-touches-whom contact intervals of every scene/speed into data/contact_tracks.bin
(read by src/contact_tracks.h, used by solveActorContactIK in src/skeleton_engine.h).

Usage:
    python tools/bake_contacts.py --dist-dir dist/OStimGTA [--out FILE] [--report FILE.json] [--workers N]
    python tools/bake_contacts.py --dist-dir dist/OStimGTA --self-test     (pose batch vs audit_animations.py)

Re-run it whenever scenes or .oanim clips change: the plugin ignores an actor's track if its clip duration differs.

Method (all in Skyrim space, i.e. the pose the animator made):
  - Effectors: L/R palm, mouth, L/R foot. Targets: the 16 kPartnerSegs of the solver + 2 feet, on every actor
    (own body allowed for hands, except own arms).
  - Per sampled frame each (target actor, segment) gets a cost from its clearance to the effector. Scene "actions"
    widen the reach and lower the cost of the segments they name. "No contact" costs 0.
  - The cheapest path through time with a fixed price per state change (Viterbi) gives the intervals, so a hand that
    hovers around a threshold does not flicker. Looping clips are solved on 3 cycles and the middle one is kept.
  - Partner clips of another duration: own phase is checked against several loops of the partner, worst case counts.

FILE (little endian), version 1
  Header, 32 bytes:
    char[4] "OCTK"; u32 version; u32 speedCount; u32 actorCount; u32 contactCount; u32 nameBytes;
    u32 fnv1a32 of everything after the header; u32 reserved (0)
  SpeedRec[speedCount], 16 bytes, sorted by key:
    u64 key = fnv1a64(lowercase scene file stem + "#" + decimal speed index); u32 firstActor; u8 actorCount; u8 pad[3]
  ActorRec[actorCount], 12 bytes: u32 firstContact; u16 contactCount; u16 pad; f32 duration of this actor's clip (s)
  ContactRec[contactCount], 16 bytes, grouped by effector, then by start:
    u8  effTarget   high nibble effector (0 L hand, 1 R hand, 2 mouth, 3 L foot, 4 R foot), low nibble target actor slot
    u8  segment     0..15 = kPartnerSegs of skeleton_engine.h; 16 / 17 = L / R foot (ankle -> toe, not for hands)
    u8  flags       1 named by a scene action, 2 whole clip (start/end/fades meaningless),
                    4 target is the genitals (no own segment: held relative to pelvis/thigh), 8 own body
    u8  confidence  0..255
    u16 start, end  phase in the EFFECTOR actor's clip, 65535 = duration; start > end = runs over the loop point
    u8  fadeIn, fadeOut  10 ms units of clip time, centred on start / end; 0 = hard edge (non-looping clip ends)
    u8  t           mean position along the segment, 255 = joint B
    i8  offset[3]   mean (effector - segment point), 4 mm units, scene axes, Skyrim scale incl. actor scale
    u8  spread      RMS deviation of the offset from its mean, 2 mm units (small = the contact is static)
    u8  action      index into the names, 0 = none
  Names: nameBytes of NUL-terminated action ids, index 0 = ""
Mouth point: head joint + headRot * (0, 0.10, -0.05) m, an estimate (no mouth bone in .oanim).
Binary, because about 7000 speeds hold tens of thousands of contacts: 0.7 MB and one read, against several MB of JSON.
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

VERSION = 1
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

F_ACTION, F_FULL, F_GENITAL, F_SELF = 1, 2, 4, 8

# Clearance (m) that still counts as contact without / with an action naming the segment
REACH_GEO = {HAND: 0.045, MOUTH: 0.045, FOOT: 0.03}
REACH_ACT, REACH_GENITAL = 0.10, 0.22
REACH_BREAST, REACH_TOY = 0.16, 0.30  # breasts stand off the spine segments; a toy is held away from the body
SWITCH_COST = 0.15   # seconds of a fully convincing contact
MIN_CONTACT = 0.20   # s
FADE = 0.30          # s
MIN_CONF = 0.30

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
# Spellings found in scenes that no data/actions alias covers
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
#  Poses
# ---------------------------------------------------------------------------------------------------------------------
def _qrot_batch(q, v):
    u, w = q[:, :3], q[:, 3:4]
    t = 2.0 * np.cross(u, v)
    return v + w * t + np.cross(u, t)


def _qslerp_half(a, b):
    b = np.where(np.sum(a * b, axis=1, keepdims=True) < 0.0, -b, b)
    s = a + b
    return s / np.maximum(np.linalg.norm(s, axis=1, keepdims=True), 1e-12)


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


_G = {}


def _init_worker(anim_dir, aliases, names):
    _G.update(anim_dir=anim_dir, aliases=aliases, names=names)


@lru_cache(maxsize=48)
def _pose_of(stem, scale):
    oa = load_oanim(os.path.join(_G["anim_dir"], stem + ".oanim"))
    if oa is None:
        return None
    with open(os.path.join(_G["anim_dir"], stem + ".oanim"), "rb") as f:
        looping = (struct.unpack("<4sIIffIHHf4I", f.read(48))[2] & 2) != 0
    return reconstruct_batch(oa, scale).astype(np.float32), float(oa["dur"]), float(oa["fps"]), looping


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


def _place(pose, actor):
    """Per-actor scene offset, as reconstructSkyrimPose applies it."""
    o = actor.get("offset")
    if not isinstance(o, dict):
        return pose
    off = np.array([float(o.get(k, 0.0)) for k in "xyz"]) * SKYRIM_TO_METERS / SCENE_SCALE
    yaw = -np.radians(float(o.get("r", o.get("rot", 0.0))))
    piv = pose[:, :1] * np.array([1.0, 1.0, 0.0])
    c, s = np.cos(yaw), np.sin(yaw)
    return (pose - piv) @ np.array([[c, s, 0.0], [-s, c, 0.0], [0.0, 0.0, 1.0]]) + piv + off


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
#  One scene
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

    baked, checks, spreads = [], [], []
    for si in range(len(speeds)):
        clips = []
        for i, a in enumerate(actors):
            stem = _resolve_stem(speeds, si, a, i)
            c = _pose_of(stem, scales[i]) if stem else None
            clips.append((_place(c[0], a), *c[1:]) if c else None)
        if any(c is None for c in clips):
            baked.append(None)
            continue
        baked.append(_bake_speed(clips, n_act, transition, actions, checks if si == 0 else None, spreads))
    return sid, baked, {"actions": checks, "n_act": n_act, "spread": spreads}


def _bake_speed(clips, n_act, transition, actions, checks, spreads):
    result = []
    for ai in range(n_act):
        pose_a, dur, fps, looping = clips[ai]
        loop = looping and not transition
        K = max(2, int(round(dur * SAMPLE_FPS)))
        times = (np.arange(K) + 0.5) * dur / K if loop else np.linspace(0.0, dur, K)
        dt = dur / K
        same = all(abs(c[1] - dur) < 0.02 for c in clips)
        loops = [0] if same or not loop else [0, 1, 2, 3, 5, 8, 13, 21]
        own = pose_a[np.clip(np.rint(times * fps).astype(int), 0, len(pose_a) - 1)]

        # segment end points of every actor: [loops, K, actors, segs, 3]
        segA = np.empty((len(loops), K, n_act, NSEG, 3), np.float32)
        segB = np.empty_like(segA)
        for bi in range(n_act):
            pb, db, fb, lb = clips[bi]
            for m, l in enumerate(loops):
                tb = times + l * dur
                tb = np.mod(tb, db) if (lb and not transition) else np.minimum(tb, db)
                P = own if bi == ai else pb[np.clip(np.rint(tb * fb).astype(int), 0, len(pb) - 1)]
                segA[m, :, bi] = P[:, SEG_A]
                segB[m, :, bi] = P[:, SEG_B]
        segA = segA.reshape(len(loops), K, -1, 3)
        segB = segB.reshape(len(loops), K, -1, 3)
        tgt_of = np.repeat(np.arange(n_act), NSEG)
        seg_of = np.tile(np.arange(NSEG), n_act)

        # clearance per effector
        eff_data = []
        for eff in range(5):
            if eff in HAND:
                palm = own[:, CJOINT_L_PALM if eff == EFF_LH else CJOINT_R_PALM]
                wrist = own[:, SLOT_L_HAND if eff == EFF_LH else SLOT_R_HAND]
                d, t, off = _seg_dist(palm[None, :, None], segA, segB)
                d = np.minimum(d, _seg_dist(wrist[None, :, None], segA, segB)[0])
            else:
                if eff == EFF_MOUTH:
                    p = own[:, CJOINT_MOUTH]
                else:
                    a, b = (SLOT_L_FOOT, SLOT_L_TOE0) if eff == EFF_LF else (SLOT_R_FOOT, SLOT_R_TOE0)
                    p = 0.5 * (own[:, a] + own[:, b])
                d, t, off = _seg_dist(p[None, :, None], segA, segB)
            worst = np.argmax(d, axis=0)[None]
            d = np.take_along_axis(d, worst, 0)[0]
            eff_data.append((d, d - SEG_R[seg_of], t[0], off[0]))

        contacts = []
        for eff in range(5):
            group = HAND if eff in HAND else (MOUTH if eff == EFF_MOUTH else FOOT)
            d, clr, t, off = eff_data[eff]
            reach = np.full(len(tgt_of), REACH_GEO[group])
            bonus = np.zeros(len(tgt_of))
            act_name = np.zeros(len(tgt_of), int)
            act_gen = np.zeros(len(tgt_of), bool)
            allowed = np.ones(len(tgt_of), bool)
            if group == HAND:
                allowed &= seg_of < 16
                allowed &= (tgt_of != ai) | np.isin(seg_of, SELF_HAND_SEGS)
                bonus[np.isin(seg_of, list(ARM_SEGS))] = 0.3  # arms move with their own IK: need better evidence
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
                # "actor does X with a hand" does not say which hand: the clearly farther one gets no extra reach
                if len(effs) == 2:
                    med = [np.median(np.min(eff_data[e][1][:, m], axis=1)) for e in effs]
                    if med[effs.index(eff)] > min(med) + 0.06:
                        r = REACH_GEO[group]
                reach[m] = np.maximum(reach[m], r)
                bonus[m] = -0.5
                act_name[m] = _G["names"][name]
                act_gen[m] = gen
            score = np.maximum(0.0, clr) + 0.5 * d
            best = np.min(np.where(allowed, score, 9.0), axis=1, keepdims=True)
            # 0 at 1.5 cm beyond the reach; -1 = convincing
            cost = np.clip((clr - reach - 0.015) / 0.03, -1.0, 4.0) + 3.0 * (score - best) + bonus
            cost = np.where(allowed, cost, 99.0)
            near = np.flatnonzero(np.min(cost, axis=0) < 0.0)  # states that can never win only slow the search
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
                if act_name[c]:
                    conf = 0.55 + 0.45 * geo
                else:
                    conf = 0.9 * geo
                if conf < MIN_CONF:
                    continue
                full = (b - a) >= K
                ln = (b - a) * dt

                def edge(at_start):
                    if full or (not loop and (a == 0 if at_start else b == K)):
                        return 0.0
                    # no longer than what lies on the other side (a contact or a gap), so at most 2 contacts overlap
                    nb = [r for r in all_runs if (r[2] % K == a % K if at_start else r[1] % K == b % K)]
                    return min([FADE, ln] + [(r[2] - r[1]) * dt for r in nb])

                mean = off[idx, c].mean(0)
                spread = float(np.sqrt(np.mean(np.sum((off[idx, c] - mean) ** 2, -1))))
                spreads.append((eff, spread))
                flags = (F_ACTION if act_name[c] else 0) | (F_FULL if full else 0) | \
                        (F_GENITAL if act_gen[c] else 0) | (F_SELF if tgt_of[c] == ai else 0)
                q16 = lambda x: int(round(min(1.0, max(0.0, x)) * 65535))
                contacts.append((
                    (eff << 4) | int(tgt_of[c]), int(seg_of[c]), flags, int(round(conf * 255)),
                    q16(a / K), q16((b / K) if b <= K else (b - K) / K),
                    min(255, int(round(edge(True) * 100))), min(255, int(round(edge(False) * 100))),
                    int(round(float(t[idx, c].mean()) * 255)),
                    *[int(np.clip(round(v / 0.004), -127, 127)) for v in mean],
                    min(255, int(round(spread / 0.002))), int(act_name[c])))
        result.append((dur, contacts))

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
#  File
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


def write_file(path, scenes, names):
    """scenes: {scene id: [None | [(dur, contacts) per actor] per speed]}"""
    recs = sorted((fnv1a64(f"{sid}#{si}".encode("utf-8")), sp)
                  for sid, sps in scenes.items() for si, sp in enumerate(sps) if sp is not None)
    for a, b in zip(recs, recs[1:]):
        if a[0] == b[0]:
            raise SystemExit("scene key hash collision")
    sb, ab, cb, na, nc = bytearray(), bytearray(), bytearray(), 0, 0
    for key, sp in recs:
        sb += struct.pack("<QIB3x", key, na, len(sp))
        for dur, cs in sp:
            ab += struct.pack("<IHHf", nc, len(cs), 0, dur)
            for c in cs:
                cb += struct.pack("<4B2H3B3b2B", *c)
            na, nc = na + 1, nc + len(cs)
    nb = b"".join(n.encode() + b"\0" for n in names)
    body = bytes(sb + ab + cb) + nb
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path + ".tmp", "wb") as f:
        f.write(struct.pack("<4s7I", b"OCTK", VERSION, len(recs), na, nc, len(nb), fnv1a32(body), 0) + body)
    os.replace(path + ".tmp", path)
    return len(recs), na, nc, 32 + len(body)


def self_test(files, anim_dir):
    worst = 0.0
    rng = np.random.default_rng(1)
    for p in rng.choice(files, 40, replace=False):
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
    return worst < 1e-6


def bake_dist(dist_dir, workers=None, log=print, progress=None, cancel=None):
    """Bakes <dist_dir>/data/contact_tracks.bin (installer). Without it solo scenes get no hand IK.
    progress(done, total) is called now and then; cancel: threading.Event to stop early (nothing written)."""
    anim_dir = os.path.join(dist_dir, "animations")
    data = os.path.join(dist_dir, "data")
    files = sorted(glob.glob(os.path.join(data, "scenes", "**", "*.json"), recursive=True))
    aliases = load_action_aliases(os.path.join(data, "actions"))
    used = sorted(PRIORS)
    names = {n: i + 1 for i, n in enumerate(used)}
    scenes = {}
    with ProcessPoolExecutor(workers or max(1, (os.cpu_count() or 4) - 2), initializer=_init_worker,
                             initargs=(anim_dir, aliases, names)) as ex:
        for k, (sid, baked, _inf) in enumerate(ex.map(bake_scene, files, chunksize=8)):
            if cancel is not None and cancel.is_set():
                ex.shutdown(cancel_futures=True)
                return None
            if baked is not None:
                scenes[sid] = baked
            if progress is not None and (k + 1) % 100 == 0:
                progress(k + 1, len(files))
    out = os.path.join(data, "contact_tracks.bin")
    tmp = out + ".tmp"
    nsp, _na, nc, _size = write_file(tmp, scenes, [""] + used)
    os.replace(tmp, out)
    log(f"[Contacts] {len(scenes)} scenes, {nsp} speeds, {nc} contacts -> {out}")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dist-dir", required=True, help="folder with animations/ and data/")
    ap.add_argument("--out", help="default: <dist-dir>/data/contact_tracks.bin")
    ap.add_argument("--report", help="write counts and the list of disagreeing scenes as JSON")
    ap.add_argument("--workers", type=int, default=max(1, (os.cpu_count() or 4) - 4))
    ap.add_argument("--filter", default="", help="only scenes whose path contains this (test bakes)")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()

    anim_dir = os.path.join(a.dist_dir, "animations")
    data = os.path.join(a.dist_dir, "data")
    files = sorted(glob.glob(os.path.join(data, "scenes", "**", "*.json"), recursive=True))
    files = [f for f in files if a.filter.lower() in f.lower()]
    if a.self_test:
        sys.exit(0 if self_test(files, anim_dir) else 1)

    aliases = load_action_aliases(os.path.join(data, "actions"))
    used = sorted(PRIORS)
    names = {n: i + 1 for i, n in enumerate(used)}
    t0 = time.time()
    scenes, info = {}, {}
    with ProcessPoolExecutor(a.workers, initializer=_init_worker, initargs=(anim_dir, aliases, names)) as ex:
        for k, (sid, baked, inf) in enumerate(ex.map(bake_scene, files, chunksize=8)):
            info[sid] = inf
            if baked is not None:
                if sid in scenes:
                    print(f"WARN: duplicate scene id {sid}")
                scenes[sid] = baked
            if (k + 1) % 1000 == 0:
                print(f"  {k + 1}/{len(files)} scenes, {time.time() - t0:.0f} s", flush=True)

    out = a.out or os.path.join(data, "contact_tracks.bin")
    nsp, na, nc, size = write_file(out, scenes, [""] + used)

    rep = {"scenes": len(files), "errors": {s: i["error"] for s, i in info.items() if "error" in i},
           "missing_clip_speeds": sum(sp is None for v in scenes.values() for sp in v),
           "speeds": nsp, "actors": na, "contacts": nc, "bytes": size}
    cnt = Counter()
    for sps in scenes.values():
        for sp in sps:
            for ai, (_, cs) in enumerate(sp or []):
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
    rep["counts"] = dict(cnt)
    per, bad = defaultdict(Counter), defaultdict(list)
    grp = {EFF_LH: "hand", EFF_MOUTH: "mouth", EFF_LF: "foot"}
    for sid, i in info.items():
        for name, e0, hit, best, other in i.get("actions", []):
            for k in (grp[e0], name):
                per[k]["total"] += 1
                per[k]["agree"] += hit
                per[k]["touch"] += hit and best <= 0.045  # would count without the wider reach of actions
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
        with open(a.report, "w", encoding="utf-8") as f:
            json.dump(rep, f, indent=1)


if __name__ == "__main__":
    main()
