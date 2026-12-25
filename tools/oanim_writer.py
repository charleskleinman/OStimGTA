#!/usr/bin/env python3
"""Shared OStimGTA binary .oanim v2 writer and structural validator.

Used by both the Havok (.hkx) converter (`tools/convert_ostim.py`) and the
monocular video-to-scene converter (`tools/video_scene`).

Binary layout (little-endian, matches `src/oanim.h` verbatim):
  1. OAnimHeader (48 bytes): `<4sIIffIHHf4I`
       magic ("OANM"), version (2), flags, duration, fps, numFrames,
       numBones (52 or 56), numAnnotations, skyPelvisHeight, reserved[4] = 0
  2. Bone slot table: `<{numBones}I` (uint32 slot IDs, slot[0] == 0 PELVIS)
  3. Packed frames (`numFrames` records, each `40 + 8*numBones` bytes):
       rootPos[3] (float32, meters, +X right, +Y forward, +Z up)
       rootRotDelta[4] (float32, xyzw unit quaternion, hemisphere continuous)
       spine0Off[3] (float32, meters, pelvis -> spine0 in character space)
       qDelta[numBones, 4] (int16, xyzw unit quaternion * 32767)
  4. Annotations (`numAnnotations` records, sorted by time ascending):
       time (float32), textLen (uint16), utf8[textLen]
"""

from __future__ import annotations

import os
import struct
from typing import Dict, Iterable, List, Optional, Sequence, Set, Tuple

import numpy as np

OANIM_MAGIC = b"OANM"
OANIM_VERSION = 2
OANIM_FLAG_HAS_ROOT_POS = 1 << 0
OANIM_FLAG_LOOPING = 1 << 1
OANIM_TARGET_FPS = 30.0
DEFAULT_SKY_PELVIS_HEIGHT_M = 0.981864


def normalize_quats(q: np.ndarray) -> np.ndarray:
    """Normalize xyzw quaternion array along the last axis; zero quats become identity."""
    q = np.asarray(q, dtype=np.float64)
    n = np.linalg.norm(q, axis=-1, keepdims=True)
    safe = np.where(n > 1e-12, n, 1.0)
    out = q / safe
    zero_mask = (n[..., 0] <= 1e-12)
    if np.any(zero_mask):
        out = out.copy()
        out[zero_mask] = np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)
    return out


def enforce_hemisphere_continuity(q: np.ndarray) -> np.ndarray:
    """Flip consecutive frames along axis 0 so dot(q[t-1], q[t]) >= 0."""
    out = np.array(q, dtype=np.float64, copy=True)
    if out.shape[0] <= 1:
        return out
    for t in range(1, out.shape[0]):
        if float(np.dot(out[t - 1], out[t])) < 0.0:
            out[t] = -out[t]
    return out


def quantize_quats_i16(q: np.ndarray) -> np.ndarray:
    """Quantize unit xyzw quaternions (F, B, 4) to int16 with per-bone hemisphere continuity."""
    q_arr = np.asarray(q, dtype=np.float64)
    if q_arr.ndim != 3 or q_arr.shape[2] != 4:
        raise ValueError(f"Expected q_deltas shape (F, B, 4), got {q_arr.shape}")
    num_frames, num_bones, _ = q_arr.shape
    out = np.empty((num_frames, num_bones, 4), dtype=np.int16)
    for bi in range(num_bones):
        qb = normalize_quats(q_arr[:, bi, :])
        qb = enforce_hemisphere_continuity(qb)
        out[:, bi, :] = np.clip(np.rint(qb * 32767.0), -32767, 32767).astype(np.int16)
    return out


def prepare_annotations(
    annotations: Iterable[Tuple[float, str]],
) -> List[Tuple[float, bytes]]:
    """Deduplicate (1 ms + case-insensitive), UTF-8 encode, and sort annotations by time."""
    seen: Set[Tuple[int, str]] = set()
    anns: List[Tuple[float, bytes]] = []
    for atime, atext in annotations:
        if not atext:
            continue
        cleaned = atext.strip()
        if not cleaned:
            continue
        t_val = float(atime)
        if not np.isfinite(t_val):
            raise ValueError(f"Non-finite annotation time: {atime}")
        dedup_key = (int(round(t_val * 1000.0)), cleaned.lower())
        if dedup_key in seen:
            continue
        seen.add(dedup_key)
        txt_bytes = cleaned.encode("utf-8")
        if len(txt_bytes) > 65535:
            txt_bytes = txt_bytes[:65535]
        anns.append((t_val, txt_bytes))
    anns.sort(key=lambda x: x[0])
    if len(anns) > 65535:
        anns = anns[:65535]
    return anns


def write_oanim_v2(
    out_oanim_path: str,
    root_pos: np.ndarray,
    root_rot_delta: np.ndarray,
    spine0_off: np.ndarray,
    q_deltas: np.ndarray,
    slot_ids: Sequence[int],
    duration: float,
    *,
    fps: float = OANIM_TARGET_FPS,
    is_looping: bool = True,
    sky_pelvis_height_m: float = DEFAULT_SKY_PELVIS_HEIGHT_M,
    annotations: Iterable[Tuple[float, str]] = (),
    src_tracks: Optional[int] = None,
) -> Dict:
    """Write a binary .oanim v2 file and return its manifest metadata dict.

    `q_deltas` may be either float (F, B, 4) unit xyzw quaternions (normalized,
    hemisphere-smoothed and quantized automatically) or already quantized int16 (F, B, 4).
    """
    slot_ids_list = [int(s) for s in slot_ids]
    num_bones = len(slot_ids_list)
    if num_bones not in (52, 56):
        raise ValueError(f"OAnim v2 expects 52 or 56 bone slots, got {num_bones}")
    if slot_ids_list[0] != 0:
        raise ValueError(f"Slot 0 must be PELVIS (0), got {slot_ids_list[0]}")

    root_pos_f32 = np.asarray(root_pos, dtype=np.float32)
    spine0_off_f32 = np.asarray(spine0_off, dtype=np.float32)
    num_frames = int(root_pos_f32.shape[0])
    if num_frames < 1:
        raise ValueError("num_frames must be >= 1")
    if root_pos_f32.shape != (num_frames, 3):
        raise ValueError(f"root_pos shape mismatch: {root_pos_f32.shape}")
    if spine0_off_f32.shape != (num_frames, 3):
        raise ValueError(f"spine0_off shape mismatch: {spine0_off_f32.shape}")

    root_rot_arr = np.asarray(root_rot_delta, dtype=np.float64)
    if root_rot_arr.shape != (num_frames, 4):
        raise ValueError(f"root_rot_delta shape mismatch: {root_rot_arr.shape}")
    root_rot_f32 = enforce_hemisphere_continuity(normalize_quats(root_rot_arr)).astype(np.float32)

    if not (
        np.all(np.isfinite(root_pos_f32))
        and np.all(np.isfinite(root_rot_f32))
        and np.all(np.isfinite(spine0_off_f32))
    ):
        raise ValueError(f"Non-finite root transform while writing {out_oanim_path}")

    q_arr = np.asarray(q_deltas)
    if q_arr.shape != (num_frames, num_bones, 4):
        raise ValueError(
            f"q_deltas shape mismatch: expected {(num_frames, num_bones, 4)}, got {q_arr.shape}"
        )
    if q_arr.dtype == np.int16:
        q_deltas_i16 = np.ascontiguousarray(q_arr, dtype=np.int16)
    else:
        if not np.all(np.isfinite(q_arr)):
            raise ValueError(f"Non-finite bone quaternion while writing {out_oanim_path}")
        q_deltas_i16 = quantize_quats_i16(q_arr)

    dur = float(duration)
    fps_val = float(fps)
    if not (np.isfinite(dur) and dur >= 0.0 and np.isfinite(fps_val) and fps_val > 0.0):
        raise ValueError(f"Invalid duration={duration} or fps={fps}")

    anns = prepare_annotations(annotations)
    num_annotations = len(anns)
    flags = OANIM_FLAG_HAS_ROOT_POS | (OANIM_FLAG_LOOPING if is_looping else 0)

    header = struct.pack(
        "<4sIIffIHHf4I",
        OANIM_MAGIC,
        OANIM_VERSION,
        flags,
        dur,
        fps_val,
        num_frames,
        num_bones,
        num_annotations,
        float(sky_pelvis_height_m),
        0,
        0,
        0,
        0,
    )
    assert len(header) == 48

    slot_table = struct.pack(f"<{num_bones}I", *slot_ids_list)

    frame_dtype = np.dtype(
        [
            ("rootPos", "<f4", (3,)),
            ("rootRotDelta", "<f4", (4,)),
            ("spine0Off", "<f4", (3,)),
            ("qDelta", "<i2", (num_bones, 4)),
        ]
    )
    frames_arr = np.empty(num_frames, dtype=frame_dtype)
    frames_arr["rootPos"] = root_pos_f32
    frames_arr["rootRotDelta"] = root_rot_f32
    frames_arr["spine0Off"] = spine0_off_f32
    frames_arr["qDelta"] = q_deltas_i16
    frames_bytes = frames_arr.tobytes()

    expected_frame_bytes = num_frames * (12 + 16 + 12 + num_bones * 8)
    assert len(frames_bytes) == expected_frame_bytes

    ann_chunks: List[bytes] = []
    for atime, txt_bytes in anns:
        ann_chunks.append(struct.pack("<fH", atime, len(txt_bytes)))
        ann_chunks.append(txt_bytes)
    ann_bytes = b"".join(ann_chunks)

    parent_dir = os.path.dirname(os.path.abspath(out_oanim_path))
    if parent_dir:
        os.makedirs(parent_dir, exist_ok=True)
    with open(out_oanim_path, "wb") as f:
        f.write(header)
        f.write(slot_table)
        f.write(frames_bytes)
        f.write(ann_bytes)

    total_bytes = len(header) + len(slot_table) + len(frames_bytes) + len(ann_bytes)
    meta: Dict = {
        "duration": round(dur, 6),
        "fps": fps_val,
        "frames": num_frames,
        "numFrames": num_frames,
        "numBones": num_bones,
        "flags": flags,
        "looping": bool(is_looping),
        "annotations": [{"time": round(t, 4), "text": b.decode("utf-8")} for t, b in anns],
        "bytes": total_bytes,
    }
    if src_tracks is not None:
        meta["srcTracks"] = int(src_tracks)
    return meta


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
    assert np.isfinite(dur) and dur >= 0.0, f"Bad duration {dur}"
    assert np.isfinite(fps) and fps > 0.0, f"Bad fps {fps}"
    assert np.isfinite(pelv_h) and pelv_h > 0.0, f"Bad skyPelvisHeight {pelv_h}"

    off = 48
    slots = struct.unpack_from(f"<{nbones}I", data, off)
    off += nbones * 4
    assert slots[0] == 0, "Slot 0 must be PELVIS"

    frame_stride = 12 + 16 + 12 + nbones * 8
    off += nframes * frame_stride
    assert off <= len(data), f"{path}: truncated frame data"

    for _ in range(nann):
        _, tlen = struct.unpack_from("<fH", data, off)
        off += 6
        _ = data[off:off + tlen].decode("utf-8")
        off += tlen
    assert off == len(data), f"{path}: trailing bytes ({len(data) - off})"
    return nframes, nbones, nann, dur
