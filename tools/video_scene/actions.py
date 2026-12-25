#!/usr/bin/env python3
"""M4 Action Semantics, Roles, Transitions & Guardrails (TZ Sections 10, 11, 14).

Features:
  - Dynamic `ActionRegistry` indexing `data/actions/*.json` (IDs, aliases, tags,
    role requirements, symmetry) without hardcoding modpack lists.
  - Geometric + temporal relational action classifier from M3 contacts & poses:
      * Directed `(type, actor, target, performer)` records.
      * Symmetric mutual detection (FF/MM/MF without imposing profile slot order, S02).
      * Strict auto-accept gates (`score >= 0.95`, `margin >= 0.15` in strict mode).
      * `ACTION_UNMAPPED` diagnostic & strict stripping of unknown action IDs (S03).
  - Slot-permutation helper (`permute_scene_slots`) preserving all actor/target/
    performer references on MF <-> FM swaps (S01).
  - Strict `OStimClimax` guardrail: never emitted automatically without explicit
    confirmation (S04).
  - Non-looping transition node builder (`origin`, `destination`, `isTransition`, S05).
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

import numpy as np

from .project import DIAG_ACTION_UNMAPPED

# Default geometric mapping from (effector, target_region) -> candidate action IDs (ordered by specificity)
_CONTACT_TO_ACTION_CANDIDATES: Dict[Tuple[str, str], List[str]] = {
    ("hand_L", "hand_L"): ["holdinghand", "holdingarm"],
    ("hand_L", "hand_R"): ["holdinghand", "holdingarm"],
    ("hand_R", "hand_L"): ["holdinghand", "holdingarm"],
    ("hand_R", "hand_R"): ["holdinghand", "holdingarm"],
    ("hand_L", "forearm_L"): ["holdingarm", "holdinghand"],
    ("hand_L", "forearm_R"): ["holdingarm", "holdinghand"],
    ("hand_R", "forearm_L"): ["holdingarm", "holdinghand"],
    ("hand_R", "forearm_R"): ["holdingarm", "holdinghand"],
    ("hand_L", "upperarm_L"): ["holdingarm", "hugging"],
    ("hand_L", "upperarm_R"): ["holdingarm", "hugging"],
    ("hand_R", "upperarm_L"): ["holdingarm", "hugging"],
    ("hand_R", "upperarm_R"): ["holdingarm", "hugging"],
    ("hand_L", "head"): ["holdinghead", "pattinghead"],
    ("hand_R", "head"): ["holdinghead", "pattinghead"],
    ("hand_L", "neck"): ["holdingneck"],
    ("hand_R", "neck"): ["holdingneck"],
    ("hand_L", "pelvis"): ["holdinghip"],
    ("hand_R", "pelvis"): ["holdinghip"],
    ("hand_L", "lower_torso"): ["holdinghip", "holdingbody"],
    ("hand_R", "lower_torso"): ["holdinghip", "holdingbody"],
    ("hand_L", "upper_torso"): ["holdingbody", "hugging"],
    ("hand_R", "upper_torso"): ["holdingbody", "hugging"],
    ("hand_L", "upper_chest"): ["holdingbody", "hugging"],
    ("hand_R", "upper_chest"): ["holdingbody", "hugging"],
    ("hand_L", "thigh_L"): ["holdingthigh", "holdingleg"],
    ("hand_L", "thigh_R"): ["holdingthigh", "holdingleg"],
    ("hand_R", "thigh_L"): ["holdingthigh", "holdingleg"],
    ("hand_R", "thigh_R"): ["holdingthigh", "holdingleg"],
    ("hand_L", "calf_L"): ["holdingleg"],
    ("hand_L", "calf_R"): ["holdingleg"],
    ("hand_R", "calf_L"): ["holdingleg"],
    ("hand_R", "calf_R"): ["holdingleg"],
    ("hand_L", "foot_L"): ["holdingfoot"],
    ("hand_L", "foot_R"): ["holdingfoot"],
    ("hand_R", "foot_L"): ["holdingfoot"],
    ("hand_R", "foot_R"): ["holdingfoot"],
    ("mouth", "head"): ["kissing", "kissingcheek"],
    ("mouth", "neck"): ["kissingneck"],
    ("mouth", "hand_L"): ["kissinghand"],
    ("mouth", "hand_R"): ["kissinghand"],
    ("mouth", "foot_L"): ["kissingfoot"],
    ("mouth", "foot_R"): ["kissingfoot"],
}


class ActionRegistry:
    """Indexes OStimGTA `data/actions/*.json` dynamically (TZ Section 10)."""

    def __init__(self, actions_dir: str | Path) -> None:
        self.actions_dir = Path(actions_dir)
        self.entries: Dict[str, Dict[str, Any]] = {}
        self.aliases: Dict[str, str] = {}
        self._load()

    def _load(self) -> None:
        if not self.actions_dir.is_dir():
            return
        for p in sorted(self.actions_dir.glob("*.json")):
            cid = p.stem.lower()
            try:
                raw = json.loads(p.read_text(encoding="utf-8-sig"))
            except Exception:
                continue
            info_str = str(raw.get("info") or "").lower()
            actor_reqs = [str(r).lower() for r in (raw.get("actor") or {}).get("requirements") or []]
            target_reqs = [str(r).lower() for r in (raw.get("target") or {}).get("requirements") or []]
            tags = [str(t).lower() for t in raw.get("tags") or []]
            symmetric = (
                "two sided" in info_str
                or "two-sided" in info_str
                or (cid in ("holdinghand", "kissing", "frenchkissing", "hugging", "cuddling"))
            )
            self.entries[cid] = {
                "id": cid,
                "aliases": [str(a).lower() for a in raw.get("aliases") or []],
                "tags": tags,
                "actor_requirements": actor_reqs,
                "target_requirements": target_reqs,
                "symmetric": symmetric,
            }
            self.aliases[cid] = cid
            for a in self.entries[cid]["aliases"]:
                self.aliases[a] = cid

    def canonicalize(self, action_type: str) -> Optional[str]:
        key = str(action_type or "").strip().lower()
        return self.aliases.get(key)

    def is_symmetric(self, canonical_id: str) -> bool:
        ent = self.entries.get(canonical_id.lower())
        return bool(ent and ent["symmetric"])

    def __contains__(self, action_type: str) -> bool:
        return self.canonicalize(action_type) is not None

    def __len__(self) -> int:
        return len(self.entries)


def validate_and_filter_actions(
    raw_actions: Sequence[Dict[str, Any]],
    registry: ActionRegistry,
    *,
    num_actors: int,
    node_id: str,
) -> Tuple[List[Dict[str, Any]], List[Dict[str, Any]]]:
    """Canonicalize and validate `actions[]` against `ActionRegistry` (S03).

    Any unknown action type emits `DIAG_ACTION_UNMAPPED` and is stripped so no
    invalid action reference can ever reach exported scene JSONs.
    """
    valid: List[Dict[str, Any]] = []
    diags: List[Dict[str, Any]] = []

    for act in raw_actions:
        raw_type = str(act.get("type") or "").strip()
        cid = registry.canonicalize(raw_type)
        if cid is None:
            diags.append({
                "code": DIAG_ACTION_UNMAPPED,
                "severity": "warning",
                "node_id": node_id,
                "action_type": raw_type,
                "message": f"Action '{raw_type}' is not present in data/actions/*.json; omitted from export.",
            })
            continue
        a_slot = int(act.get("actor", 0))
        t_slot = int(act.get("target", a_slot))
        if not (0 <= a_slot < num_actors and 0 <= t_slot < num_actors):
            continue
        entry: Dict[str, Any] = {
            "type": cid,
            "actor": a_slot,
            "target": t_slot,
        }
        if "performer" in act and act["performer"] is not None:
            p_slot = int(act["performer"])
            if 0 <= p_slot < num_actors:
                entry["performer"] = p_slot
        valid.append(entry)

    return valid, diags


def classify_segment_actions(
    contacts: Sequence[Dict[str, Any]],
    actor_index_to_slot: Dict[int, int],
    seg_f0: int,
    seg_f1: int,
    registry: ActionRegistry,
    *,
    root_pos_all: Optional[np.ndarray] = None,
    mode: str = "draft",
) -> Tuple[List[Dict[str, Any]], List[Dict[str, Any]]]:
    """Classify relational OStimGTA actions from M3 contacts within `[seg_f0, seg_f1)`.

    Returns:
        accepted_actions: OStimGTA `actions[]` dicts passing the mode's confidence gate
        candidates: full list of scored candidate action dicts (for project `scene.json` / review UI)
    """
    seg_len = max(1, seg_f1 - seg_f0)
    # Accumulate overlap & confidence per (actor_slot, target_slot, effector, region)
    pair_edges: Dict[Tuple[int, int, str, str], List[Dict[str, Any]]] = {}
    for edge in contacts:
        if edge.get("target_index", -1) < 0:
            continue
        if edge.get("is_self", False):
            # Section 10: unknown self-touch stays in contacts[] geometry without inventing narrow action
            continue
        a_slot = actor_index_to_slot.get(int(edge["actor_index"]))
        t_slot = actor_index_to_slot.get(int(edge["target_index"]))
        if a_slot is None or t_slot is None or a_slot == t_slot:
            continue
        ef0, ef1 = int(edge["span_frames"][0]), int(edge["span_frames"][1])
        ov = max(0, min(seg_f1, ef1) - max(seg_f0, ef0))
        if ov < 3:
            continue
        key = (a_slot, t_slot, str(edge["effector"]), str(edge["region"]))
        pair_edges.setdefault(key, []).append({**edge, "_overlap": ov})

    # Detect mutual (two-sided) contacts for symmetric actions (e.g. kissing, holdinghand)
    def _has_reverse(a_s: int, t_s: int, eff_prefix: str) -> bool:
        for (ka, kt, ke, _kr) in pair_edges:
            if ka == t_s and kt == a_s and ke.startswith(eff_prefix):
                return True
        return False

    candidates: List[Dict[str, Any]] = []
    seen_canonical: set[Tuple[str, int, int]] = set()

    # Compute per-actor motion energy in segment to estimate `performer` if clearly leading
    motion_energy: Dict[int, float] = {}
    if root_pos_all is not None and seg_f1 - seg_f0 >= 3:
        for a_idx, slot in actor_index_to_slot.items():
            vel = np.diff(root_pos_all[seg_f0:seg_f1, a_idx, :], axis=0)
            motion_energy[slot] = float(np.mean(np.linalg.norm(vel, axis=-1)))

    for (a_slot, t_slot, eff, region), elist in sorted(pair_edges.items()):
        cand_types = _CONTACT_TO_ACTION_CANDIDATES.get((eff, region))
        if not cand_types:
            continue

        primary_cid = None
        for ct in cand_types:
            cid = registry.canonicalize(ct)
            if cid is not None:
                primary_cid = cid
                break
        if primary_cid is None:
            continue

        total_ov = sum(e["_overlap"] for e in elist)
        cov = min(1.0, total_ov / seg_len)
        mean_c = float(np.mean([float(e["confidence"]) for e in elist]))
        is_mutual = _has_reverse(a_slot, t_slot, "mouth" if eff == "mouth" else "hand")

        # Symmetric actions (S02): normalize pair ordering without forcing NPC sex/profile order
        sym = registry.is_symmetric(primary_cid)
        if sym:
            pair_a, pair_t = (min(a_slot, t_slot), max(a_slot, t_slot))
        else:
            pair_a, pair_t = a_slot, t_slot

        if (primary_cid, pair_a, pair_t) in seen_canonical:
            continue
        seen_canonical.add((primary_cid, pair_a, pair_t))

        # Calibrated score & runner-up margin
        score = 0.55 * mean_c + 0.35 * cov + (0.12 if is_mutual and sym else 0.0)
        score = round(float(np.clip(score, 0.0, 0.99)), 4)
        runner_up = 0.50 if len(cand_types) > 1 else 0.30
        margin = round(max(0.0, score - runner_up), 4)

        # Estimate performer only when one actor clearly leads movement (Section 10)
        performer: Optional[int] = None
        if pair_a in motion_energy and pair_t in motion_energy:
            ea = motion_energy[pair_a] + 1e-6
            et = motion_energy[pair_t] + 1e-6
            if ea >= 1.6 * et:
                performer = pair_a
            elif et >= 1.6 * ea:
                performer = pair_t

        cand: Dict[str, Any] = {
            "type": primary_cid,
            "actor": pair_a,
            "target": pair_t,
            "symmetric": sym,
            "mutual_observed": is_mutual,
            "score": score,
            "margin": margin,
            "coverage": round(cov, 3),
            "evidence": [f"{eff}->{region}"],
        }
        if performer is not None:
            cand["performer"] = performer
        candidates.append(cand)

    # Auto-accept gate (Section 10 & 16)
    min_score = 0.95 if mode == "strict" else 0.78
    min_margin = 0.15 if mode == "strict" else 0.10

    accepted: List[Dict[str, Any]] = []
    for c in candidates:
        if c["score"] >= min_score and c["margin"] >= min_margin:
            rec: Dict[str, Any] = {
                "type": c["type"],
                "actor": c["actor"],
                "target": c["target"],
            }
            if "performer" in c:
                rec["performer"] = c["performer"]
            accepted.append(rec)

    return accepted, candidates


def filter_safe_annotations(
    annotations: Sequence[Dict[str, Any]],
) -> List[Dict[str, Any]]:
    """Strip unconfirmed `OStimClimax` events (S04, TZ Section 11).

    `OStimClimax` requires an explicit `confirmed=True` or `provenance='manual'`
    marker; automatic detection must never emit it on the final frame.
    """
    out: List[Dict[str, Any]] = []
    for ev in annotations:
        txt = str(ev.get("text") or "").strip()
        if txt.lower() == "ostimclimax":
            if not (ev.get("confirmed") is True or ev.get("provenance") == "manual"):
                continue
        out.append(dict(ev))
    return out


def permute_scene_slots(
    scene_node: Dict[str, Any],
    perm: Sequence[int],
) -> Dict[str, Any]:
    """Permute actor slots consistently across `actors[]` and `actions[]` (S01).

    `perm[new_slot] = old_slot`. For example, `perm = [1, 0]` swaps slot 0 and 1.
    Returns a new deep-copied scene dict with all actor/target/performer/animationIndex
    references updated consistently.
    """
    n = len(scene_node.get("actors") or [])
    if sorted(perm) != list(range(n)):
        raise ValueError(f"Invalid permutation {perm} for {n} actors")
    old_to_new = {old_i: new_i for new_i, old_i in enumerate(perm)}

    out = json.loads(json.dumps(scene_node))
    old_actors = out.get("actors") or []
    new_actors = []
    for new_i, old_i in enumerate(perm):
        a = dict(old_actors[old_i])
        a["animationIndex"] = new_i
        new_actors.append(a)
    out["actors"] = new_actors

    new_actions = []
    for act in out.get("actions") or []:
        a_new = dict(act)
        if "actor" in a_new:
            a_new["actor"] = old_to_new[int(a_new["actor"])]
        if "target" in a_new:
            a_new["target"] = old_to_new[int(a_new["target"])]
        if "performer" in a_new and a_new["performer"] is not None:
            a_new["performer"] = old_to_new[int(a_new["performer"])]
        new_actions.append(a_new)
    out["actions"] = new_actions
    return out


def build_transition_node(
    node_id: str,
    origin_node_id: str,
    destination_node_id: str,
    *,
    modpack: str,
    duration_s: float,
    actors: List[Dict[str, Any]],
    actions: Optional[List[Dict[str, Any]]] = None,
    furniture: str = "",
) -> Dict[str, Any]:
    """Build a non-looping OStimGTA transition node (S05, TZ Section 11).

    Sets `origin`, `destination`, and `isTransition = True` (matching OStimGTA
    GraphTable rules where non-empty destination marks a transition node).
    """
    return {
        "name": f"{node_id} transition",
        "modpack": modpack,
        "length": round(float(duration_s), 6),
        "defaultSpeed": 0,
        "origin": origin_node_id.lower(),
        "destination": destination_node_id.lower(),
        "isTransition": True,
        "tags": [f"{len(actors)}p", "videoscene", "transition"],
        "furniture": furniture,
        "noRandomSelection": True,
        "speeds": [
            {
                "animation": node_id.lower(),
                "playbackSpeed": 1.0,
                "displaySpeed": 1.0,
            }
        ],
        "actors": actors,
        "actions": list(actions or []),
        "navigations": [],
    }
