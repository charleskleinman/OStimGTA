#!/usr/bin/env python3
"""Body-shape (complexion) estimation from video & Anny 3D skinned mesh builder.

Implements:
  - Per-track body phenotype aggregation from Multi-HMR 2 `p.shape` outputs
    (`gender`, `age`, `muscle`, `weight`, `height`, `proportions`, `cupsize`, `firmness`)
    plus metric anthropometry from 3D joints (height, shoulder width, hip width,
    OStimGTA `scale`).
  - Fallback anthropometric estimator from saved 3D joints for previously analyzed
    projects that don't have raw `p.shape` cached yet.
  - `AnnyBodyMeshBuilder`: builds the real Anny 3D human body mesh (13,718 verts,
    27,420 triangles) configured to each actor's exact video-inferred complexion,
    with skinning weights collapsed onto the 22 canonical OStimGTA bones for
    real-time 60+ FPS WebGL2 GPU skinning in the Review Studio.
"""

from __future__ import annotations

import threading
from typing import Any, Dict, List, Optional, Sequence, Tuple

import numpy as np

from .retarget import ANNY_TO_OSTIM_52, C_ANNY_TO_OSTIM

# Canonical OStimGTA bone indices 0..21 (matching audit_animations.py)
NUM_SKIN_BONES = 22
REFERENCE_HEIGHT_M = 1.70

DEFAULT_PHENOTYPE: Dict[str, float] = {
    "gender": 0.50,      # 0 = male, 1 = female in Anny
    "age": 0.67,         # 0.67 = adult (~25-30 y.o.) in Anny; <0.55 is child proportions!
    "muscle": 0.50,
    "weight": 0.50,
    "height": 0.50,
    "proportions": 0.50,
}


def describe_build_ru(phenotype: Dict[str, float], height_m: float) -> str:
    """Human-readable Russian summary of inferred body complexion."""
    w = float(phenotype.get("weight", 0.5))
    m = float(phenotype.get("muscle", 0.5))
    g = float(phenotype.get("gender", 0.5))

    if w < 0.36:
        build = "стройное"
    elif w > 0.64:
        build = "плотное"
    elif m > 0.62:
        build = "атлетичное"
    else:
        build = "среднее"

    fig = "жен. тип" if g >= 0.60 else ("муж. тип" if g <= 0.40 else "нейтр. тип")
    return f"{int(round(height_m * 100))} см · {build} ({fig})"


def _anthropometry_from_joints(joints_w: np.ndarray) -> Tuple[float, float, float]:
    """Estimate (height_m, shoulder_width_m, hip_width_m) from (N, 52, 3) OStimGTA joints."""
    if joints_w is None or joints_w.size == 0:
        return REFERENCE_HEIGHT_M, 0.38, 0.30

    valid = np.all(np.isfinite(joints_w[:, :22, :]), axis=(1, 2))
    j = joints_w[valid]
    if j.shape[0] == 0:
        return REFERENCE_HEIGHT_M, 0.38, 0.30

    # Bone-chain height: head_top(head+0.13) -> neck -> spine2 -> spine1 -> spine0 -> pelvis -> thigh -> calf -> foot + 0.08
    def _med_len(a: int, b: int) -> float:
        d = np.linalg.norm(j[:, b] - j[:, a], axis=-1)
        return float(np.median(d))

    torso = _med_len(0, 1) + _med_len(1, 2) + _med_len(2, 3) + _med_len(3, 4) + _med_len(4, 5)
    leg_l = _med_len(14, 15) + _med_len(15, 16)
    leg_r = _med_len(18, 19) + _med_len(19, 20)
    height_m = torso + 0.5 * (leg_l + leg_r) + 0.21  # +head crown + foot sole
    height_m = float(np.clip(height_m, 1.35, 2.10))

    sh_w = float(np.clip(_med_len(7, 11), 0.26, 0.56))
    hip_w = float(np.clip(_med_len(14, 18), 0.16, 0.42))
    return height_m, sh_w, hip_w


def aggregate_body_profile(
    shapes_list: Sequence[np.ndarray],
    phenotype_labels: Sequence[str],
    joints_w: Optional[np.ndarray] = None,
) -> Dict[str, Any]:
    """Aggregate per-frame Multi-HMR 2 `p.shape` + 3D joints into a constant track body profile."""
    pheno = dict(DEFAULT_PHENOTYPE)
    source = "anthropometry_fallback"

    if shapes_list and phenotype_labels:
        mat = np.stack([np.asarray(s, dtype=np.float64) for s in shapes_list], axis=0)
        med = np.median(mat, axis=0)
        for i, lbl in enumerate(phenotype_labels):
            if i < len(med) and np.isfinite(med[i]):
                val = float(np.clip(med[i], 0.0, 1.0))
                if str(lbl) == "age":
                    val = max(0.66, val)  # Keep adult head/body proportions in Anny
                elif str(lbl) == "weight":
                    # Multi-HMR 2 biases raw weight high (~0.80-0.88 even on slim adults);
                    # recalibrate toward realistic neutral adult range unless extreme.
                    val = float(np.clip(0.32 + (val - 0.50) * 0.45, 0.25, 0.78))
                elif str(lbl) == "muscle":
                    # Multi-HMR 2 biases raw muscle low (~0.10-0.20); lift to realistic baseline.
                    val = float(np.clip(0.42 + (val - 0.15) * 0.60, 0.30, 0.80))
                pheno[str(lbl)] = round(val, 3)
        source = "multihmr2_anny_phenotype"

    height_m, sh_w, hip_w = _anthropometry_from_joints(joints_w) if joints_w is not None else (
        REFERENCE_HEIGHT_M, 0.38, 0.30
    )

    # Multi-HMR 2 outputs near-neutral gender (~0.45-0.60) for both men and women.
    # Blend with metric 3D anthropometry (shoulder/hip ratio + stature) to reliably separate builds.
    # In Anny 22-bone joints: upperarm01 L-R / upperleg01 L-R is ~1.46-1.60 for adult males,
    # ~1.30-1.43 for adult females.
    ratio = sh_w / max(hip_w, 0.12)
    g_anthro = float(np.clip(1.0 - (ratio - 1.34) / 0.22, 0.08, 0.92))
    h_cue = float(np.clip(1.0 - (height_m - 1.62) / 0.18, 0.05, 0.95))
    g_est = 0.50 * g_anthro + 0.50 * h_cue
    h_est = float(np.clip((height_m - 1.55) / 0.35, 0.15, 0.85))

    if source == "anthropometry_fallback":
        pheno["gender"] = round(float(np.clip(g_est, 0.1, 0.9)), 3)
        pheno["age"] = 0.67
        pheno["height"] = round(h_est, 3)
        pheno["weight"] = 0.46
        pheno["muscle"] = round(float(np.clip(0.45 + (0.5 - pheno["gender"]) * 0.30, 0.35, 0.72)), 3)
    else:
        # If Multi-HMR 2 gender is ambiguous (0.35..0.65), trust 3D anthropometry stronger
        raw_g = float(pheno.get("gender", 0.5))
        if 0.35 <= raw_g <= 0.65:
            blended_g = 0.30 * raw_g + 0.70 * g_est
        else:
            blended_g = 0.60 * raw_g + 0.40 * g_est
        pheno["gender"] = round(float(np.clip(blended_g, 0.08, 0.92)), 3)
        pheno["height"] = round(float(np.clip(0.4 * float(pheno.get("height", h_est)) + 0.6 * h_est, 0.15, 0.88)), 3)
        # Male build naturally carries slightly more muscle than female build
        pheno["muscle"] = round(
            float(np.clip(float(pheno.get("muscle", 0.45)) + (0.5 - pheno["gender"]) * 0.22, 0.30, 0.80)),
            3,
        )

    scale = round(float(np.clip(height_m / REFERENCE_HEIGHT_M, 0.85, 1.15)), 3)
    return {
        "source": source,
        "height_m": round(height_m, 3),
        "shoulder_width_m": round(sh_w, 3),
        "hip_width_m": round(hip_w, 3),
        "scale": scale,
        "summary_ru": describe_build_ru(pheno, height_m),
        "phenotype": pheno,
    }


def refine_group_body_profiles(profiles: List[Dict[str, Any]]) -> None:
    """In-place relative build refinement across a multi-actor group (e.g. M/F pair).

    When two actors have a clear stature & shoulder-to-hip contrast, separates
    ambiguous neutral gender estimates cleanly into male/female Anny builds.
    """
    if len(profiles) != 2:
        return
    p0, p1 = profiles[0], profiles[1]
    score0 = float(p0.get("height_m", 1.7)) * 2.0 + (
        float(p0.get("shoulder_width_m", 0.38)) / max(float(p0.get("hip_width_m", 0.25)), 0.12)
    )
    score1 = float(p1.get("height_m", 1.7)) * 2.0 + (
        float(p1.get("shoulder_width_m", 0.38)) / max(float(p1.get("hip_width_m", 0.25)), 0.12)
    )
    if abs(score0 - score1) < 0.12:
        return
    larger, smaller = (p0, p1) if score0 > score1 else (p1, p0)
    gl = float(larger["phenotype"].get("gender", 0.5))
    gs = float(smaller["phenotype"].get("gender", 0.5))
    # Separate when the pair has clear stature/shoulder contrast and wasn't explicitly same-sex extreme
    if gl < 0.82 and gs > 0.35:
        larger["phenotype"]["gender"] = round(min(gl, 0.10), 3)
        larger["phenotype"]["muscle"] = round(max(float(larger["phenotype"].get("muscle", 0.5)), 0.62), 3)
        larger["summary_ru"] = describe_build_ru(larger["phenotype"], float(larger.get("height_m", 1.75)))
        smaller["phenotype"]["gender"] = round(max(gs, 0.90), 3)
        smaller["phenotype"]["muscle"] = round(min(float(smaller["phenotype"].get("muscle", 0.45)), 0.42), 3)
        smaller["summary_ru"] = describe_build_ru(smaller["phenotype"], float(smaller.get("height_m", 1.65)))


def _build_anny_to_ostim22_bone_map(bm: Any) -> Tuple[np.ndarray, np.ndarray]:
    """Map every Anny bone index (0..B-1) to its nearest canonical OStimGTA bone (0..21).

    Returns:
        anny_to_22: (B_anny,) int32 array mapping each Anny bone -> OStim slot 0..21
        slot_to_anny: (22,) int32 array giving the primary Anny bone index for each OStim slot 0..21
    """
    labels = list(bm.bone_labels)
    name_to_idx = {name: i for i, name in enumerate(labels)}
    parents = [int(p) for p in bm.bone_parents]

    # Direct mapping for canonical slots 0..21 from ANNY_TO_OSTIM_52
    direct: Dict[int, int] = {}
    slot_to_anny = np.zeros(NUM_SKIN_BONES, dtype=np.int32)
    for slot_id, anny_name in ANNY_TO_OSTIM_52:
        if 0 <= slot_id < NUM_SKIN_BONES and anny_name in name_to_idx:
            a_idx = name_to_idx[anny_name]
            direct[a_idx] = slot_id
            slot_to_anny[slot_id] = a_idx

    anny_to_22 = np.zeros(len(labels), dtype=np.int32)
    for b_idx in range(len(labels)):
        cur = b_idx
        mapped = 0  # fallback pelvis
        visited = set()
        while cur >= 0 and cur not in visited:
            visited.add(cur)
            if cur in direct:
                mapped = direct[cur]
                break
            cur = parents[cur] if cur < len(parents) else -1
        anny_to_22[b_idx] = mapped

    return anny_to_22, slot_to_anny


def _compute_vertex_normals(verts: np.ndarray, tris: np.ndarray) -> np.ndarray:
    """Compute smooth area-weighted per-vertex normals for `(V, 3)` verts and `(F, 3)` tris."""
    v0 = verts[tris[:, 0]]
    v1 = verts[tris[:, 1]]
    v2 = verts[tris[:, 2]]
    fn = np.cross(v1 - v0, v2 - v0)
    vn = np.zeros_like(verts, dtype=np.float64)
    np.add.at(vn, tris[:, 0], fn)
    np.add.at(vn, tris[:, 1], fn)
    np.add.at(vn, tris[:, 2], fn)
    lens = np.linalg.norm(vn, axis=-1, keepdims=True)
    vn = np.where(lens > 1e-9, vn / np.maximum(lens, 1e-9), np.array([0.0, 1.0, 0.0]))
    return vn.astype(np.float32)


class AnnyBodyMeshBuilder:
    """Lazy-loaded Anny body mesh generator for WebGL2 GPU skinning."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._bm: Any = None
        self._tris: Optional[np.ndarray] = None           # (F, 3) uint32
        self._skin_bones: Optional[np.ndarray] = None     # (V, 4) uint8
        self._skin_weights: Optional[np.ndarray] = None   # (V, 4) float32
        self._slot_to_anny: Optional[np.ndarray] = None   # (22,) int32
        self._mesh_cache: Dict[str, Tuple[np.ndarray, np.ndarray, np.ndarray]] = {}

    def _ensure_loaded(self) -> None:
        if self._bm is not None:
            return
        with self._lock:
            if self._bm is not None:
                return
            import anny

            bm = anny.create_fullbody_model(all_phenotypes=False, local_changes=False)
            tris = bm.get_triangular_faces().detach().cpu().numpy().astype(np.uint32)
            anny_to_22, slot_to_anny = _build_anny_to_ostim22_bone_map(bm)

            raw_idx = bm.vertex_bone_indices.detach().cpu().numpy()   # (V, 9)
            raw_w = bm.vertex_bone_weights.detach().cpu().numpy()     # (V, 9)
            V = raw_idx.shape[0]

            # Collapse 9 Anny bone weights per vertex onto 22 OStimGTA slots, keep top-4
            skin_bones = np.zeros((V, 4), dtype=np.uint8)
            skin_weights = np.zeros((V, 4), dtype=np.float32)
            for v in range(V):
                acc: Dict[int, float] = {}
                for k in range(raw_idx.shape[1]):
                    w = float(raw_w[v, k])
                    if w <= 1e-6:
                        continue
                    slot = int(anny_to_22[int(raw_idx[v, k])])
                    acc[slot] = acc.get(slot, 0.0) + w
                top4 = sorted(acc.items(), key=lambda kv: kv[1], reverse=True)[:4]
                if not top4:
                    skin_bones[v, 0] = 0
                    skin_weights[v, 0] = 1.0
                else:
                    s_sum = sum(w for _, w in top4)
                    for j, (slot, w) in enumerate(top4):
                        skin_bones[v, j] = slot
                        skin_weights[v, j] = w / max(s_sum, 1e-8)

            self._bm = bm
            self._tris = tris
            self._skin_bones = skin_bones
            self._skin_weights = skin_weights
            self._slot_to_anny = slot_to_anny

    def get_topology(self) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
        """Return `(tris [F,3] uint32, skin_bones [V,4] uint8, skin_weights [V,4] float32)`."""
        self._ensure_loaded()
        assert self._tris is not None and self._skin_bones is not None and self._skin_weights is not None
        return self._tris, self._skin_bones, self._skin_weights

    def build_rest_mesh(
        self,
        phenotype: Optional[Dict[str, float]] = None,
        scale: float = 1.0,
    ) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
        """Generate rest-pose `(verts [V,3], normals [V,3], rest_bone_pos [22,3])` in OStimGTA space.

        Cached by quantized phenotype + scale so UI slider drags and playback are instant.
        """
        self._ensure_loaded()
        import torch

        ph = dict(DEFAULT_PHENOTYPE)
        if phenotype:
            for k in self._bm.phenotype_labels:
                if k in phenotype and phenotype[k] is not None:
                    ph[k] = float(np.clip(phenotype[k], 0.0, 1.0))

        cache_key = ",".join(f"{k}:{ph.get(k, 0.5):.2f}" for k in self._bm.phenotype_labels) + f"|s:{scale:.2f}"
        with self._lock:
            if cache_key in self._mesh_cache:
                return self._mesh_cache[cache_key]

            ph_tensors = {
                k: torch.tensor([ph.get(k, 0.5)], dtype=torch.float32)
                for k in self._bm.phenotype_labels
            }
            with torch.no_grad():
                out = self._bm(phenotype_kwargs=ph_tensors)

            verts_anny = out["vertices"][0].detach().cpu().numpy().astype(np.float64)       # (V, 3)
            bone_poses_anny = out["bone_poses"][0].detach().cpu().numpy().astype(np.float64)  # (B, 4, 4)

            # Convert Anny (+X left, -Y forward, +Z up) -> OStimGTA (+X right, +Y forward, +Z up)
            verts_os = verts_anny @ C_ANNY_TO_OSTIM.T
            bones_os = bone_poses_anny[self._slot_to_anny, :3, 3] @ C_ANNY_TO_OSTIM.T  # (22, 3)

            # Center around pelvis (slot 0) and apply optional scale override
            pelvis0 = bones_os[0].copy()
            verts_os = (verts_os - pelvis0[None, :]) * float(scale)
            bones_os = (bones_os - pelvis0[None, :]) * float(scale)

            # Flip triangle winding? det(C_ANNY_TO_OSTIM) = +1 (180 deg Z rotation), so winding is preserved!
            normals_os = _compute_vertex_normals(verts_os, self._tris)

            res = (
                verts_os.astype(np.float32),
                normals_os.astype(np.float32),
                bones_os.astype(np.float32),
            )
            if len(self._mesh_cache) > 64:
                self._mesh_cache.clear()
            self._mesh_cache[cache_key] = res
            return res
