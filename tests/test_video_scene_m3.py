#!/usr/bin/env python3
"""M3 Regression & Acceptance Tests for Interactions, Contacts & IK Refinement.

Covers TZ Sections 08, 09, 13 and acceptance.csv scenarios:
  1. C01 — Solo self-contact (hand on own thigh) without inventing a partner.
  2. C02 — Synchronized pair with visible gap -> zero false sticking.
  3. C03 — Sliding hand along partner's torso -> classified as `slide`,
           IK solver corrects normal gap without locking tangential sliding
           and strictly preserves bone lengths (0.0 mm stretch).
  4. C05 — Knee / foot support on floor -> stored as `support` in project,
           never assigned a fake OCTK effector code.
  5. C06 — Partner-change boundary: actor switches hand from a02 to a03 ->
           exact boundary frame detected.
  6. T03 — 3 actors, left hand on a02 and right hand on a03 simultaneously ->
           two distinct simultaneous contact edges with exact directions.
"""

from __future__ import annotations

import sys
from pathlib import Path

import numpy as np
from scipy.spatial.transform import Rotation

REPO_ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from audit_animations import (  # noqa: E402
    CJOINT_L_PALM,
    CJOINT_R_PALM,
    K_SKY_REST_OFF,
    SLOT_L_FOREARM,
    SLOT_L_HAND,
    SLOT_L_THIGH,
    SLOT_L_UPPERARM,
    SLOT_R_FOREARM,
    SLOT_R_HAND,
    SLOT_R_UPPERARM,
    SLOT_SPINE0,
    SLOT_SPINE1,
    SLOT_SPINE2,
)
from video_scene.contacts import detect_shot_contacts, reconstruct_group_joints  # noqa: E402
from video_scene.solver import refine_shot_contacts, solve_two_bone_arm_ik  # noqa: E402


def _make_neutral_actors(T: int, root_positions: list[tuple[float, float, float]]):
    A = len(root_positions)
    rp = np.zeros((T, A, 3), dtype=np.float64)
    for a, xyz in enumerate(root_positions):
        rp[:, a, :] = np.array(xyz, dtype=np.float64)
    s0 = np.broadcast_to(K_SKY_REST_OFF[SLOT_SPINE0][None, None, :], (T, A, 3)).copy()
    qd = np.zeros((T, A, 52, 4), dtype=np.float64)
    qd[:, :, :, 3] = 1.0
    t_arr = np.arange(T, dtype=np.float64) / 30.0
    return t_arr, rp, s0, qd


def _aim_arm_to_target(
    rp: np.ndarray,
    s0: np.ndarray,
    qd: np.ndarray,
    actor_idx: int,
    side: str,
    target_pos_t: np.ndarray,
) -> None:
    """Use analytic 2-bone IK to place actor's left or right palm at `target_pos_t` (T, 3)."""
    joints, bone_R = reconstruct_group_joints(rp, s0, qd)
    if side == "L":
        sh_s, el_s, wr_s, palm_j = SLOT_L_UPPERARM, SLOT_L_FOREARM, SLOT_L_HAND, CJOINT_L_PALM
    else:
        sh_s, el_s, wr_s, palm_j = SLOT_R_UPPERARM, SLOT_R_FOREARM, SLOT_R_HAND, CJOINT_R_PALM

    T = rp.shape[0]
    for t in range(T):
        p_sh = joints[t, actor_idx, sh_s]
        p_el = joints[t, actor_idx, el_s]
        p_wr = joints[t, actor_idx, wr_s]
        p_palm = joints[t, actor_idx, palm_j]
        palm_off = p_palm - p_wr
        tgt_wr = target_pos_t[t] - palm_off
        new_Ru, new_Rl, _ = solve_two_bone_arm_ik(
            p_sh, p_el, p_wr, bone_R[t, actor_idx, sh_s], bone_R[t, actor_idx, el_s], tgt_wr
        )
        qd[t, actor_idx, sh_s] = Rotation.from_matrix(new_Ru).as_quat()
        qd[t, actor_idx, el_s] = Rotation.from_matrix(new_Rl).as_quat()


def test_c01_solo_self_contact() -> None:
    T = 45
    t_arr, rp, s0, qd = _make_neutral_actors(T, [(0.0, 0.0, 1.0)])
    joints, _ = reconstruct_group_joints(rp, s0, qd)
    # Place left palm directly on own left thigh midpoint (radius 0.11 + 0.032 = 0.142)
    thigh_mid = 0.5 * (joints[:, 0, SLOT_L_THIGH] + joints[:, 0, 15])
    target = thigh_mid + np.array([-0.14, 0.0, 0.0])[None, :]
    _aim_arm_to_target(rp, s0, qd, 0, "L", target)

    contacts, _ = detect_shot_contacts("s_c01", t_arr, rp, s0, qd, ["a01"], fps=30.0)
    self_edges = [c for c in contacts if c["effector"] == "hand_L" and c["is_self"]]
    assert len(self_edges) == 1, f"Expected solo self-contact on hand_L, got: {contacts}"
    assert self_edges[0]["actor_id"] == "a01" and self_edges[0]["target_id"] == "a01"
    assert self_edges[0]["region"] == "thigh_L"
    assert self_edges[0]["mode"] == "hold"
    print(f"[PASS] C01 solo self-contact: {self_edges[0]['actor_id']}.{self_edges[0]['effector']} -> self.{self_edges[0]['region']} ({self_edges[0]['mode']})")


def test_c02_synchronized_pair_visible_gap_no_stick() -> None:
    T = 45
    t_arr, rp, s0, qd = _make_neutral_actors(T, [(0.0, 0.0, 1.0), (0.85, 0.0, 1.0)])
    # Both actors sway identically in X by 0.25m, keeping 0.85m separation (clear gap > 0.20m)
    sway = 0.25 * np.sin(2.0 * np.pi * t_arr / 1.5)
    rp[:, 0, 0] += sway
    rp[:, 1, 0] += sway

    contacts, _ = detect_shot_contacts("s_c02", t_arr, rp, s0, qd, ["a01", "a02"], fps=30.0)
    inter = [c for c in contacts if c["target_id"] in ("a01", "a02") and not c["is_self"]]
    assert len(inter) == 0, f"False sticking between synchronized pair: {inter}"
    print("[PASS] C02 synchronized pair with visible gap: 0 false inter-actor contacts")


def test_c03_slide_preserves_tangential_motion_and_bone_lengths() -> None:
    T = 60
    # Actor 0 faces Actor 1 at y=+0.45m
    t_arr, rp, s0, qd = _make_neutral_actors(T, [(0.0, 0.0, 1.0), (0.0, 0.48, 1.0)])
    joints, _ = reconstruct_group_joints(rp, s0, qd)

    # Slide a01's right palm vertically along a02's torso (spine0 -> spine2) at constant radial gap ~0.025m
    p_s0 = joints[:, 1, SLOT_SPINE0]
    p_s2 = joints[:, 1, SLOT_SPINE2]
    alpha = np.linspace(0.05, 0.95, T)[:, None]
    torso_line = (1.0 - alpha) * p_s0 + alpha * p_s2
    # Stand off toward -Y by (torso_r=0.14 + eff_r=0.032 + gap=0.025) = 0.197m
    target = torso_line + np.array([0.0, -0.197, 0.0])[None, :]
    _aim_arm_to_target(rp, s0, qd, 0, "R", target)

    contacts, _ = detect_shot_contacts("s_c03", t_arr, rp, s0, qd, ["a01", "a02"], fps=30.0)
    r_edges = [c for c in contacts if c["actor_id"] == "a01" and c["effector"] == "hand_R" and c["target_id"] == "a02"]
    assert len(r_edges) >= 1, f"Expected slide contact on a02 torso, got: {contacts}"
    assert any(c["mode"] == "slide" for c in r_edges), f"Expected mode=='slide', got: {[c['mode'] for c in r_edges]}"

    # Refine with 2-bone IK solver and verify:
    #  1) bone lengths unchanged (< 0.01 mm error)
    #  2) tangential Z travel is preserved (not locked!)
    joints_before, _ = reconstruct_group_joints(rp, s0, qd)
    z_travel_before = float(np.ptp(joints_before[:, 0, CJOINT_R_PALM, 2]))

    qd_ref, metrics = refine_shot_contacts(rp, s0, qd, contacts)
    joints_after, _ = reconstruct_group_joints(rp, s0, qd_ref)
    z_travel_after = float(np.ptp(joints_after[:, 0, CJOINT_R_PALM, 2]))

    assert metrics["max_bone_len_err_mm"] < 0.01, f"Bone stretched: {metrics}"
    assert z_travel_after >= 0.85 * z_travel_before, (
        f"Tangential slide locked: before={z_travel_before:.3f}m, after={z_travel_after:.3f}m"
    )
    assert metrics["after_gap_p50_mm"] <= metrics["before_gap_p50_mm"] + 1.0
    print(
        f"[PASS] C03 slide & IK solver: mode={[c['mode'] for c in r_edges]}, "
        f"z_travel={z_travel_before:.3f}->{z_travel_after:.3f}m, "
        f"gap_p50={metrics['before_gap_p50_mm']}->{metrics['after_gap_p50_mm']}mm, "
        f"bone_err={metrics['max_bone_len_err_mm']}mm"
    )


def test_c05_knee_and_foot_support_not_leaked_to_octk() -> None:
    T = 30
    # Lower pelvis so knees (SLOT_L_CALF / SLOT_R_CALF) rest right near z=0.055m (floor z=0)
    t_arr, rp, s0, qd = _make_neutral_actors(T, [(0.0, 0.0, 0.56)])
    contacts, _ = detect_shot_contacts("s_c05", t_arr, rp, s0, qd, ["a01"], fps=30.0, floor_z=0.0)
    knee_sup = [c for c in contacts if c["effector"] in ("knee_L", "knee_R") and c["mode"] == "support"]
    assert len(knee_sup) >= 1, f"Expected knee support contact on floor, got: {contacts}"
    for c in knee_sup:
        assert c["target_id"] == "env:floor"
        assert c["octk_effector"] is None, "Knee support must not have an OCTK effector code"
    print(f"[PASS] C05 knee support in project only: {len(knee_sup)} edges, octk_effector=None")


def test_c06_partner_change_boundary() -> None:
    T = 90  # 3.0s
    # a01 in center, a02 on right-front (+0.32, +0.35), a03 on right-back (+0.32, -0.35)
    t_arr, rp, s0, qd = _make_neutral_actors(
        T, [(0.0, 0.0, 1.0), (0.35, 0.32, 1.0), (0.35, -0.32, 1.0)]
    )
    joints, _ = reconstruct_group_joints(rp, s0, qd)

    # First 45 frames: a01.hand_R holds a02's torso; next 45 frames: a01.hand_R holds a03's torso
    tgt = np.zeros((T, 3), dtype=np.float64)
    tgt[:45] = joints[:45, 1, SLOT_SPINE1] + np.array([-0.16, -0.04, 0.0])
    tgt[45:] = joints[45:, 2, SLOT_SPINE1] + np.array([-0.16, +0.04, 0.0])
    _aim_arm_to_target(rp, s0, qd, 0, "R", tgt)

    contacts, boundaries = detect_shot_contacts("s_c06", t_arr, rp, s0, qd, ["a01", "a02", "a03"], fps=30.0)
    b_r = [b for b in boundaries if b["actor_id"] == "a01" and b["effector"] == "hand_R"]
    assert len(b_r) == 1, f"Expected 1 partner-change boundary, got: {boundaries}"
    assert b_r[0]["from_target"] == "a02" and b_r[0]["to_target"] == "a03"
    assert abs(b_r[0]["frame"] - 45) <= 3, f"Boundary frame off: {b_r[0]}"
    print(f"[PASS] C06 partner-change boundary: frame={b_r[0]['frame']} ({b_r[0]['from_target']} -> {b_r[0]['to_target']})")


def test_t03_three_actors_dual_hand_different_targets() -> None:
    T = 45
    # a01 center, a02 to left (-0.42, 0.25), a03 to right (+0.42, 0.25)
    t_arr, rp, s0, qd = _make_neutral_actors(
        T, [(0.0, 0.0, 1.0), (-0.42, 0.25, 1.0), (0.42, 0.25, 1.0)]
    )
    joints, _ = reconstruct_group_joints(rp, s0, qd)

    tgt_l = joints[:, 1, SLOT_SPINE1] + np.array([+0.15, -0.05, 0.0])
    tgt_r = joints[:, 2, SLOT_SPINE1] + np.array([-0.15, -0.05, 0.0])
    _aim_arm_to_target(rp, s0, qd, 0, "L", tgt_l)
    _aim_arm_to_target(rp, s0, qd, 0, "R", tgt_r)

    contacts, _ = detect_shot_contacts("s_t03", t_arr, rp, s0, qd, ["a01", "a02", "a03"], fps=30.0)
    l_edges = [c for c in contacts if c["actor_id"] == "a01" and c["effector"] == "hand_L" and c["target_id"] == "a02"]
    r_edges = [c for c in contacts if c["actor_id"] == "a01" and c["effector"] == "hand_R" and c["target_id"] == "a03"]
    assert len(l_edges) >= 1 and len(r_edges) >= 1, f"Expected dual simultaneous contacts, got: {contacts}"
    print(
        f"[PASS] T03 3P dual-hand different targets: "
        f"hand_L->{l_edges[0]['target_id']}.{l_edges[0]['region']}, "
        f"hand_R->{r_edges[0]['target_id']}.{r_edges[0]['region']}"
    )


def main() -> int:
    test_c01_solo_self_contact()
    test_c02_synchronized_pair_visible_gap_no_stick()
    test_c03_slide_preserves_tangential_motion_and_bone_lengths()
    test_c05_knee_and_foot_support_not_leaked_to_octk()
    test_c06_partner_change_boundary()
    test_t03_three_actors_dual_hand_different_targets()
    print("\nALL M3 TESTS PASSED (6/6)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
