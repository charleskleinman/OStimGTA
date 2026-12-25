#!/usr/bin/env python3
"""M5 Safe Atomic Video-Pack Installer & Registry (TZ Section 14, F05, F06).

Installs a verified staging package into an existing OStimGTA `dist/OStimGTA`
(or game) directory with:
  - Separate `data/video_packs.json` registry (never pretends to be an HKX pack,
    supports re-applying after full HKX reconversion).
  - Cross-pack conflict detection on clip stems and scene JSON paths.
  - Full pre-install backup and byte-exact rollback on any mid-install error (F06).
  - Manifest merging preserving all existing packs without duplicates (F05).
  - Clean single-pack uninstallation + OCTK v1 re-bake.
"""

from __future__ import annotations

import hashlib
import shutil
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import bake_contacts as bc  # noqa: E402

from .project import load_json, save_json

REGISTRY_REL = Path("data") / "video_packs.json"


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def _load_registry(target_dir: Path) -> Dict[str, Any]:
    reg_path = target_dir / REGISTRY_REL
    if reg_path.is_file():
        return load_json(reg_path)
    return {"schema_version": "1.0", "packs": {}}


def install_video_pack(
    staging_dir: str | Path,
    target_dir: str | Path,
    *,
    pack_id: str,
    rebake_octk: bool = True,
    workers: int = 1,
    force: bool = False,
    _inject_failure_after_copy: Optional[Callable[[], None]] = None,
) -> Dict[str, Any]:
    """Atomically install a staging package into `target_dir` with byte-exact rollback.

    Args:
        staging_dir: Path to compiled staging directory (`animations/`, `data/`).
        target_dir: Path to OStimGTA installation directory.
        pack_id: Unique lowercase identifier for this video pack in `video_packs.json`.
        rebake_octk: Re-bake `data/contact_tracks.bin` across the full target_dir.
        workers: Worker count for `bake_contacts.bake_dist`.
        force: Allow overwriting files owned by another pack.
        _inject_failure_after_copy: Test hook to simulate a mid-install crash (F06).
    """
    src = Path(staging_dir).resolve()
    dst = Path(target_dir).resolve()
    pack_key = pack_id.strip().lower()
    if not pack_key:
        raise ValueError("pack_id must be non-empty")

    src_manifest_path = src / "animations" / "manifest.json"
    if not src_manifest_path.is_file():
        raise FileNotFoundError(f"Staging manifest not found: {src_manifest_path}")
    src_manifest = load_json(src_manifest_path)
    src_anims: Dict[str, Any] = dict(src_manifest.get("animations") or {})

    # Collect staging files to install (relative to staging_dir)
    clip_rels: List[Path] = []
    for stem in sorted(src_anims.keys()):
        p = src / "animations" / f"{stem}.oanim"
        if not p.is_file():
            raise FileNotFoundError(f"Staging clip missing: {p}")
        clip_rels.append(Path("animations") / f"{stem}.oanim")

    scene_rels: List[Path] = []
    src_scenes_root = src / "data" / "scenes"
    if src_scenes_root.is_dir():
        for sp in sorted(src_scenes_root.rglob("*.json")):
            scene_rels.append(sp.relative_to(src))

    all_new_rels = clip_rels + scene_rels

    # Ensure target directories exist
    (dst / "animations").mkdir(parents=True, exist_ok=True)
    (dst / "data" / "scenes").mkdir(parents=True, exist_ok=True)

    reg = _load_registry(dst)
    existing_packs: Dict[str, Any] = reg.get("packs") or {}
    owned_by_self = set((existing_packs.get(pack_key) or {}).get("files") or [])

    # Conflict check against other installed packs / existing files
    dst_manifest_path = dst / "animations" / "manifest.json"
    dst_manifest = load_json(dst_manifest_path) if dst_manifest_path.is_file() else {
        "version": src_manifest.get("version", 2),
        "fps": src_manifest.get("fps", 30),
        "animations": {},
    }
    dst_anims = dict(dst_manifest.get("animations") or {})

    if not force:
        for rel in all_new_rels:
            rel_str = rel.as_posix()
            if (dst / rel).exists() and rel_str not in owned_by_self:
                raise FileExistsError(
                    f"Install conflict: '{rel_str}' already exists in {dst} and is not owned by pack '{pack_key}'."
                )

    # Create transaction backup of every file that will be modified or overwritten
    backup_dir = Path(tempfile.mkdtemp(prefix="ostimgta_install_bak_"))
    backed_up: List[Tuple[Path, Path]] = []  # (rel_path, backup_file)
    existed_before: set[str] = set()
    created_files: List[Path] = []

    meta_rels = [
        Path("animations") / "manifest.json",
        Path("data") / "contact_tracks.bin",
        REGISTRY_REL,
    ]
    for rel in meta_rels + all_new_rels:
        target_file = dst / rel
        if target_file.is_file():
            existed_before.add(rel.as_posix())
            bak_file = backup_dir / rel
            bak_file.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(target_file, bak_file)
            backed_up.append((rel, bak_file))

    try:
        # 1. Copy clips and scene JSONs
        for rel in all_new_rels:
            dst_file = dst / rel
            dst_file.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src / rel, dst_file)
            if rel.as_posix() not in existed_before:
                created_files.append(dst_file)

        # Optional failure injection for F06 rollback verification
        if _inject_failure_after_copy is not None:
            _inject_failure_after_copy()

        # 2. Merge manifest.json preserving all existing keys (F05)
        merged_anims = {**dst_anims, **src_anims}
        dst_manifest["animations"] = merged_anims
        save_json(dst_manifest_path, dst_manifest)
        if (Path("animations") / "manifest.json").as_posix() not in existed_before:
            created_files.append(dst_manifest_path)

        # 3. Update separate video_packs.json registry
        existing_packs[pack_key] = {
            "pack_id": pack_key,
            "installed_at_utc": datetime.now(timezone.utc).isoformat(),
            "source_staging": str(src),
            "clip_stems": sorted(src_anims.keys()),
            "files": [r.as_posix() for r in all_new_rels],
            "file_sha256": {r.as_posix(): _sha256_file(dst / r) for r in all_new_rels},
        }
        reg["packs"] = existing_packs
        save_json(dst / REGISTRY_REL, reg)
        if REGISTRY_REL.as_posix() not in existed_before:
            created_files.append(dst / REGISTRY_REL)

        # 4. Re-bake OCTK v1 on full target_dir
        if rebake_octk:
            bc.bake_dist(str(dst), workers=workers)
            if (Path("data") / "contact_tracks.bin").as_posix() not in existed_before:
                created_files.append(dst / "data" / "contact_tracks.bin")

        return {
            "status": "installed",
            "pack_id": pack_key,
            "target_dir": str(dst),
            "installed_clips": len(clip_rels),
            "installed_scenes": len(scene_rels),
            "total_manifest_clips": len(merged_anims),
            "rebaked_octk": rebake_octk,
        }

    except Exception:
        # Byte-exact rollback (F06)
        for cf in reversed(created_files):
            try:
                if cf.is_file():
                    cf.unlink()
            except OSError:
                pass
        for rel, bak_file in backed_up:
            dst_file = dst / rel
            dst_file.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(bak_file, dst_file)
        raise
    finally:
        shutil.rmtree(backup_dir, ignore_errors=True)


def uninstall_video_pack(
    target_dir: str | Path,
    pack_id: str,
    *,
    rebake_octk: bool = True,
    workers: int = 1,
) -> Dict[str, Any]:
    """Remove a single installed video pack cleanly without touching other packs."""
    dst = Path(target_dir).resolve()
    pack_key = pack_id.strip().lower()
    reg = _load_registry(dst)
    packs = reg.get("packs") or {}
    if pack_key not in packs:
        raise KeyError(f"Video pack '{pack_key}' is not installed in {dst}")

    entry = packs.pop(pack_key)
    removed_files = 0
    for rel_str in entry.get("files") or []:
        f = dst / rel_str
        if f.is_file():
            f.unlink()
            removed_files += 1

    # Clean clip entries from manifest.json
    dst_manifest_path = dst / "animations" / "manifest.json"
    if dst_manifest_path.is_file():
        manifest = load_json(dst_manifest_path)
        anims = dict(manifest.get("animations") or {})
        for stem in entry.get("clip_stems") or []:
            anims.pop(stem, None)
        manifest["animations"] = anims
        save_json(dst_manifest_path, manifest)

    reg["packs"] = packs
    save_json(dst / REGISTRY_REL, reg)

    if rebake_octk:
        bc.bake_dist(str(dst), workers=workers)

    return {
        "status": "uninstalled",
        "pack_id": pack_key,
        "removed_files": removed_files,
        "rebaked_octk": rebake_octk,
    }
