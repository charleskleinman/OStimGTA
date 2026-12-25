#!/usr/bin/env python3
"""M4 Regression & Acceptance Tests for Action Semantics, Roles & Transitions.

Covers TZ Sections 10, 11, 14 and acceptance.csv scenarios:
  1. ActionRegistry dynamic indexing of `dist/OStimGTA/data/actions/*.json` + aliases.
  2. S01 — MF <-> FM slot permutation updates all actor/target/performer & animationIndex refs.
  3. S02 — Symmetric / mutual action (FF/MM holdinghand, kissing) without forcing NPC profile order.
  4. S03 — Unmapped action ID emits `ACTION_UNMAPPED` and is stripped from exported scene JSON.
  5. S04 — Unconfirmed `OStimClimax` on final frame is stripped; confirmed manual climax allowed.
  6. S05 — One-way transition node sets `origin`, `destination`, `isTransition=True` without forcing loop.
"""

from __future__ import annotations

import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from video_scene.actions import (  # noqa: E402
    ActionRegistry,
    build_transition_node,
    classify_segment_actions,
    filter_safe_annotations,
    permute_scene_slots,
    validate_and_filter_actions,
)
from video_scene.project import DIAG_ACTION_UNMAPPED  # noqa: E402


def _get_registry() -> ActionRegistry:
    reg = ActionRegistry(REPO_ROOT / "dist" / "OStimGTA" / "data" / "actions")
    assert len(reg) >= 50, f"Expected >= 50 indexed OStimGTA actions, got {len(reg)}"
    assert reg.canonicalize("holdhands") == "holdinghand"
    assert reg.canonicalize("kiss") == "kissing"
    assert reg.is_symmetric("holdinghand")
    assert reg.is_symmetric("kissing")
    return reg


def test_s01_slot_permutation_invariance() -> None:
    scene = {
        "name": "Pair Test",
        "actors": [
            {"intendedSex": "male", "animationIndex": 0, "scale": 1.0},
            {"intendedSex": "female", "animationIndex": 1, "scale": 1.0},
        ],
        "actions": [
            {"type": "holdinghip", "actor": 0, "target": 1, "performer": 0},
            {"type": "holdinghand", "actor": 1, "target": 0},
        ],
    }
    swapped = permute_scene_slots(scene, [1, 0])
    assert swapped["actors"][0]["intendedSex"] == "female"
    assert swapped["actors"][0]["animationIndex"] == 0
    assert swapped["actors"][1]["intendedSex"] == "male"
    assert swapped["actors"][1]["animationIndex"] == 1
    assert swapped["actions"][0] == {"type": "holdinghip", "actor": 1, "target": 0, "performer": 1}
    assert swapped["actions"][1] == {"type": "holdinghand", "actor": 0, "target": 1}
    print("[PASS] S01 slot permutation invariance (MF <-> FM)")


def test_s02_symmetric_mutual_action_classification() -> None:
    reg = _get_registry()
    # Mutual hand-holding between slot 0 and slot 1 (FF/MM/any profile)
    contacts = [
        {
            "actor_index": 0, "target_index": 1, "is_self": False,
            "effector": "hand_R", "region": "hand_L",
            "span_frames": [0, 60], "confidence": 0.94, "mode": "hold",
        },
        {
            "actor_index": 1, "target_index": 0, "is_self": False,
            "effector": "hand_L", "region": "hand_R",
            "span_frames": [0, 60], "confidence": 0.92, "mode": "hold",
        },
    ]
    accepted, cands = classify_segment_actions(
        contacts, {0: 0, 1: 1}, 0, 60, reg, mode="strict"
    )
    assert len(accepted) == 1, f"Expected 1 strict auto-accepted holdinghand, got {accepted} (cands={cands})"
    assert accepted[0]["type"] == "holdinghand"
    assert cands[0]["mutual_observed"] is True
    assert cands[0]["score"] >= 0.95 and cands[0]["margin"] >= 0.15
    print(f"[PASS] S02 mutual symmetric action: {accepted[0]} (score={cands[0]['score']}, margin={cands[0]['margin']})")


def test_s03_unmapped_action_stripped_with_diagnostic() -> None:
    reg = _get_registry()
    raw = [
        {"type": "holdhands", "actor": 0, "target": 1},          # alias -> holdinghand (valid)
        {"type": "nonexistent_custom_pack_act", "actor": 0, "target": 1},  # invalid -> ACTION_UNMAPPED
    ]
    valid, diags = validate_and_filter_actions(raw, reg, num_actors=2, node_id="vid_s03")
    assert len(valid) == 1 and valid[0]["type"] == "holdinghand"
    assert len(diags) == 1 and diags[0]["code"] == DIAG_ACTION_UNMAPPED
    print(f"[PASS] S03 unmapped action stripped: valid={valid}, diag={diags[0]['code']}")


def test_s04_no_automatic_climax() -> None:
    raw_anns = [
        {"time": 1.0, "text": "OStimPeak"},
        {"time": 2.9, "text": "OStimClimax"},  # automatic/unconfirmed -> must be stripped
    ]
    safe = filter_safe_annotations(raw_anns)
    assert [e["text"] for e in safe] == ["OStimPeak"]

    # Explicit manual confirmation is allowed
    confirmed_anns = [
        {"time": 1.0, "text": "OStimPeak"},
        {"time": 2.9, "text": "OStimClimax", "confirmed": True},
    ]
    safe2 = filter_safe_annotations(confirmed_anns)
    assert [e["text"] for e in safe2] == ["OStimPeak", "OStimClimax"]
    print("[PASS] S04 OStimClimax guardrail (auto stripped, manual allowed)")


def test_s05_transition_node_structure() -> None:
    tr = build_transition_node(
        "vid_trans_01",
        origin_node_id="vid_pose_a",
        destination_node_id="vid_pose_b",
        modpack="VideoScene",
        duration_s=1.5,
        actors=[{"animationIndex": 0, "scale": 1.0}, {"animationIndex": 1, "scale": 1.0}],
    )
    assert tr["isTransition"] is True
    assert tr["origin"] == "vid_pose_a"
    assert tr["destination"] == "vid_pose_b"
    assert "loop" not in tr["tags"] and "transition" in tr["tags"]
    assert tr["navigations"] == []
    print("[PASS] S05 transition node (origin/destination/isTransition, no forced loop)")


def main() -> int:
    reg = _get_registry()
    print(f"[PASS] ActionRegistry indexed {len(reg)} actions from dist/OStimGTA/data/actions")
    test_s01_slot_permutation_invariance()
    test_s02_symmetric_mutual_action_classification()
    test_s03_unmapped_action_stripped_with_diagnostic()
    test_s04_no_automatic_climax()
    test_s05_transition_node_structure()
    print("\nALL M4 TESTS PASSED (6/6)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
