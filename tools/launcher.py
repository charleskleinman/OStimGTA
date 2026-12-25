#!/usr/bin/env python3
"""
OStimGTA Standalone GUI Installer & Pack Manager (tkinter, dark OStim theme).

Features:
  - Bilingual RU / EN UI (auto-detected from Windows locale + instant toggle).
  - Auto-detects VODKA / Larp / VIctory mods folder, ViceHook.dll, and OStimGTA.asi.
  - Built-in OStimNG base (GPL-3.0) + universal importer for any GitHub repo or local .zip/.7z OStim pack.
  - Preserves existing installed packs on OStimGTA.asi updates and auto-bakes contact_tracks.bin.
  - Persistent download & extract cache in %LOCALAPPDATA%\\OStimGTA_Installer\\cache\\
    plus incremental .oanim manifest cache reuse in convert_ostim.py.
  - Thread-safe live progress bar (MB/s download speed, extraction, clip conversion),
    safe cancellation, and collapsible log panel.
  - Strict one-button Install / Update: already-installed packs are auto-checked,
    OStimGTA.asi is auto-updated from GitHub Releases (SHA-256 verified), and pack
    download/conversion is skipped entirely when nothing changed.
  - PyInstaller --onefile ready (multiprocessing.freeze_support()).
"""

from __future__ import annotations

import ctypes
import glob
import hashlib
import json
import locale
import multiprocessing
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
import urllib.request
import webbrowser
import zipfile
import re
from dataclasses import dataclass, field, replace
from typing import Callable, Dict, List, Optional, Set, Tuple

import tkinter as tk
from tkinter import filedialog, messagebox, ttk

try:
    import requests  # type: ignore
except ImportError:
    requests = None

# Ensure sibling tools/ modules can be imported in both dev and frozen modes
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

try:
    import convert_ostim  # noqa: E402
except ImportError:
    from tools import convert_ostim  # type: ignore  # noqa: E402
try:
    import bake_contacts  # noqa: E402
except ImportError:
    from tools import bake_contacts  # type: ignore  # noqa: E402

# ---------------------------------------------------------------------------
# Constants, Palette & Base Pack Catalog
# ---------------------------------------------------------------------------

APP_TITLE = "OStimGTA Installer"
APP_VERSION = "5.0.0.1"
VICEHOOK_RELEASES_URL = "https://github.com/0x000NULL/vicehook/releases"
OSTIMGTA_RELEASES_API = "https://api.github.com/repos/charleskleinman/OStimGTA/releases/latest"
ASI_NAME = "OStimGTA.asi"
USER_AGENT = f"OStimGTA-Installer/{APP_VERSION}"

# OStim Dark Palette
BG_MAIN = "#13151C"
BG_CARD = "#1C1F2B"
BG_CARD_ALT = "#232738"
BG_INPUT = "#0E1016"
BORDER = "#2C3144"
ACCENT = "#E93F8F"
ACCENT_HOVER = "#FF58A6"
ACCENT_DISABLED = "#582841"
TEXT_PRIMARY = "#E6E8F0"
TEXT_SECONDARY = "#949BA8"
COLOR_GREEN = "#3AD186"
COLOR_AMBER = "#F5B749"
COLOR_RED = "#F05D6C"
COLOR_CYAN = "#4FC3F7"
COLOR_PURPLE = "#B58BFF"


@dataclass(frozen=True)
class DownloadItem:
    key: str                               # unique cache filename stem
    url: str                               # verified direct HTTP 200 URL (pinned fallback)
    github_release_repo: Optional[str] = None
    asset_substring: Optional[str] = None  # match release asset filename (case-insensitive)
    extract_subdir: str = ""               # relative subdir under pack_dir (empty = pack_dir root)


@dataclass(frozen=True)
class PackInfo:
    pack_id: str                           # canonical convert_ostim pack name
    display_en: str
    display_ru: str
    scenes: int
    approx_mb: int
    cache_folder: str                      # folder name under cache/packs/ (or special "__base__")
    page_url: str
    downloads: Tuple[DownloadItem, ...]
    required: bool = False
    needs_assorted_patches: bool = False
    manual_only: bool = False
    tier: int = 2                          # licence tier: 1 open, 2 no licence, 3 Skyrim-only, 4 porting forbidden
    repo: str = ""                         # owner/name on GitHub: copied by the row button, matched by the importer
    generic: bool = False                  # added through the universal importer (layout auto-detected)
    note: str = ""                         # imported packs: the repository description from GitHub
    anims: int = 0                         # animation clips (.hkx) the pack brings


PACK_CATALOG: List[PackInfo] = [
    PackInfo(
        pack_id="OStim",
        display_en="OStimNG Base (Required)",
        display_ru="OStimNG База (обязательно)",
        scenes=374,
        approx_mb=85,
        cache_folder="__base__",
        page_url="https://github.com/VersuchDrei/OStimNG",
        downloads=(
            DownloadItem(
                key="ostimng_main",
                url="https://github.com/VersuchDrei/OStimNG/archive/refs/heads/main.zip",
            ),
        ),
        required=True,
        tier=1,
        repo="VersuchDrei/OStimNG",
        anims=972,
    ),
]


@dataclass(frozen=True)
class ReferencePack:
    """Read-only directory entry shown for user reference (copy link only, never auto-downloaded)."""
    pack_id: str
    display_en: str
    display_ru: str
    scenes: int
    anims: int
    tier: int                              # 1 open licence, 2 no licence, 3 Skyrim-only, 4 porting forbidden
    repos: Tuple[str, ...] = ()            # GitHub owner/name links copied by the row button
    page_url: str = ""                     # External mod page URL (e.g. Nexus Mods) when not on GitHub
    note_ru: str = ""
    note_en: str = ""

    @property
    def repo(self) -> str:
        return self.repos[0] if self.repos else ""


# Short per-pack note for PACK_CATALOG entries (OStim base).
PACK_NOTES: Dict[str, Tuple[str, str]] = {
    "OStim": ("GPL-3.0", "GPL-3.0"),
}

# Informational reference directory grouped by licence tier (copy-link only).
REFERENCE_PACKS: List[ReferencePack] = [
    ReferencePack(
        pack_id="OARE",
        display_en="OARE (Open Animations Romance & Erotica)",
        display_ru="OARE (Романтика и эротика)",
        scenes=289,
        anims=1672,
        tier=1,
        repos=("acepleiades/OARE-for-OStim-SA",),
        note_ru="Своя лицензия: перенос в другие игры прямо разрешён",
        note_en="Own licence: retargeting to other games explicitly allowed",
    ),
    ReferencePack(
        pack_id="SolePurpose",
        display_en="Sole Purpose for OStim Standalone",
        display_ru="Sole Purpose for OStim Standalone",
        scenes=36,
        anims=72,
        tier=1,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/109637",
        note_ru="CallMeMoon: перенос в другие игры разрешён с указанием автора",
        note_en="CallMeMoon: porting to other games allowed with author credit",
    ),
    ReferencePack(
        pack_id="Lovemaking",
        display_en="Lovemaking Compendium",
        display_ru="Lovemaking Compendium",
        scenes=353,
        anims=714,
        tier=2,
        repos=("MoonTheAtticLover/Lovemaking-Compendium-for-OStim-Standalone",),
    ),
    ReferencePack(
        pack_id="NCK30",
        display_en="NCK30's Animations (Adapted)",
        display_ru="NCK30's Animations (Adapted)",
        scenes=172,
        anims=322,
        tier=2,
        repos=("tetherball88/NCK30-s-Animations-for-Ostim-Standalone",),
    ),
    ReferencePack(
        pack_id="OSex",
        display_en="OSex Port (Vanilla + Attire + DualWield)",
        display_ru="OSex Port (Vanilla + Attire + DualWield)",
        scenes=382,
        anims=1230,
        tier=2,
        repos=(
            "tetherball88/OStim-OSA-animations-port",
            "legendofceo/skyrim_osex_se",
            "legendofceo/skyrim_osex_se_plugin_dualwield",
        ),
        note_ru="Анимации CEO, порт tetherball88",
        note_en="CEO's animations, tetherball88 port",
    ),
    ReferencePack(
        pack_id="Community",
        display_en="OStim Community Resource",
        display_ru="OStim Community Resource",
        scenes=40,
        anims=91,
        tier=2,
        repos=("acepleiades/OStim-Community-Resource",),
        note_ru="Автор за открытую лицензию, но меши/текстуры чужие",
        note_en="Author wants it open, but meshes/textures belong to others",
    ),
    ReferencePack(
        pack_id="FlufyFox",
        display_en="FlufyFox Animations for OStim Standalone",
        display_ru="FlufyFox Animations for OStim Standalone",
        scenes=183,
        anims=360,
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/163176",
        note_ru="Анимации FlufyFox, порт Foamimi",
        note_en="FlufyFox's animations, Foamimi port",
    ),
    ReferencePack(
        pack_id="Mitos",
        display_en="Mitos Animations for OStim Standalone",
        display_ru="Mitos Animations for OStim Standalone",
        scenes=57,
        anims=108,
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/193385",
        note_ru="Анимации Mitos, порт Foamimi",
        note_en="Mitos's animations, Foamimi port",
    ),
    ReferencePack(
        pack_id="Mike24",
        display_en="Mike24 Animations for OStim Standalone",
        display_ru="Mike24 Animations for OStim Standalone",
        scenes=16,
        anims=30,
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/161612",
        note_ru="Анимации Mike24, порт Foamimi",
        note_en="Mike24's animations, Foamimi port",
    ),
    ReferencePack(
        pack_id="Billyy",
        display_en="Billyy's Animations (Adapted)",
        display_ru="Billyy's Animations (Adapted)",
        scenes=2027,
        anims=4261,
        tier=3,
        repos=("tetherball88/billyys-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="Leito",
        display_en="Leito's Animations (Adapted)",
        display_ru="Leito's Animations (Adapted)",
        scenes=405,
        anims=563,
        tier=3,
        repos=("tetherball88/leitos-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="Nibbles",
        display_en="Nibbles' Animations (Adapted)",
        display_ru="Nibbles' Animations (Adapted)",
        scenes=348,
        anims=604,
        tier=3,
        repos=("tetherball88/nibbles-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="Anub",
        display_en="Anub's Animations",
        display_ru="Anub's Animations",
        scenes=1114,
        anims=1970,
        tier=4,
        repos=("tetherball88/anubs-port-to-ostim-sa",),
    ),
]


def parse_github_repo(text: str) -> Optional[str]:
    """'https://github.com/o/r/...', 'github.com/o/r.git' or 'o/r' -> 'o/r'."""
    t = text.strip().strip("<>\"' ")
    m = re.match(r"^(?:https?://)?(?:www\.)?github\.com/([\w.-]+)/([\w.-]+)", t, re.I)
    if not m:
        m = re.match(r"^([\w.-]+)/([\w.-]+)$", t)
    if not m:
        return None
    owner, name = m.group(1), m.group(2)
    if name.lower().endswith(".git"):
        name = name[:-4]
    return f"{owner}/{name}" if owner and name else None


def imported_packs_file() -> str:
    local_app = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return os.path.join(local_app, "OStimGTA_Installer", "imported_packs.json")


def generic_pack_info(rec: Dict[str, object]) -> PackInfo:
    repo = str(rec.get("repo") or "")
    title = str(rec.get("title") or (repo.split("/")[-1] if repo else rec["pack_id"]))
    return PackInfo(
        pack_id=str(rec["pack_id"]),
        display_en=title,
        display_ru=title,
        scenes=int(rec.get("scenes", 0)),
        approx_mb=int(rec.get("mb", 0)),
        cache_folder=str(rec["folder"]),
        page_url=f"https://github.com/{repo}" if repo else "",
        downloads=(DownloadItem(key=str(rec["key"]), url=str(rec.get("url") or "")),),
        tier=int(rec.get("tier", 0)),
        repo=repo,
        generic=True,
        note=str(rec.get("description") or ""),
        anims=int(rec.get("hkx", 0) or 0),
    )


def load_imported_packs() -> List[Dict[str, object]]:
    try:
        with open(imported_packs_file(), encoding="utf-8") as f:
            data = json.load(f)
        return [r for r in data if isinstance(r, dict) and r.get("pack_id") and (r.get("repo") or r.get("archive"))]
    except (OSError, ValueError):
        return []


def save_imported_packs(records: List[Dict[str, object]]) -> None:
    path = imported_packs_file()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(records, f, ensure_ascii=False, indent=1)


def register_generic(rec: Dict[str, object]) -> PackInfo:
    pk = generic_pack_info(rec)
    if pk.pack_id not in {p.pack_id for p in PACK_CATALOG}:
        PACK_CATALOG.append(pk)
    convert_ostim.register_generic_pack(pk.pack_id, pk.cache_folder)
    return pk

PACK_BY_ID: Dict[str, PackInfo] = {p.pack_id: p for p in PACK_CATALOG}
for _rec in load_imported_packs():
    try:
        _pk = register_generic(_rec)
        PACK_BY_ID[_pk.pack_id] = _pk
    except (KeyError, ValueError, TypeError):
        pass


def stale_packs_present(mods_dir: str) -> Set[str]:
    """Pack folders in <mods>/OStimGTA/data/scenes/ that this installer build does not know (older install)."""
    if not mods_dir:
        return set()
    scenes_root = os.path.join(mods_dir, "OStimGTA", "data", "scenes")
    try:
        return {e for e in os.listdir(scenes_root)
                if os.path.isdir(os.path.join(scenes_root, e)) and e not in PACK_BY_ID}
    except OSError:
        return set()


# ---------------------------------------------------------------------------
# Bilingual Strings (RU / EN)
# ---------------------------------------------------------------------------

STRINGS: Dict[str, Dict[str, str]] = {
    "ru": {
        "subtitle": "Установщик и менеджер паков анимаций для GTA (VODKA / Larp / VIctory)",
        "lang_btn": "EN",
        "sec_mods": "1. Папка модов (ViceHook mods\\ или VISE plugins\\)",
        "browse": "Обзор…",
        "open_folder": "Открыть папку",
        "vh_found": "ViceHook.dll найден",
        "vise_found": "VISE + ViceHook.dll найден",
        "vh_missing": "ViceHook.dll / VISE не найден",
        "vh_download": "Скачать ViceHook ↗",
        "asi_install_cb": "Установить / обновить OStimGTA.asi",
        "asi_checking": "Проверка обновлений OStimGTA.asi…",
        "asi_gh_available": "Доступен v{ver} (GitHub)",
        "asi_gh_current": "Актуален v{ver} (GitHub)",
        "asi_local_only": "GitHub недоступен — будет использован OStimGTA.asi рядом с установщиком",
        "asi_unavailable": "GitHub недоступен, OStimGTA.asi рядом с установщиком нет",
        "asi_found_in_mods": "OStimGTA.asi уже в папке модов",
        "reconvert_cb": "Переконвертировать заново",
        "sec_packs": "2. Паки анимаций",
        "preset_base": "База (1 клик, ~10 сек)",
        "preset_rec": "Рекомендуемый",
        "preset_all": "Выбрать все GitHub-паки",
        "col_pack": "Пак",
        "col_scenes": "Сцены",
        "col_anims": "Анимации",
        "col_size": "Размер",
        "col_source": "Источник",
        "col_status": "Статус",
        "badge_gh": "GitHub 1-Click",
        "badge_local": "Локальный ZIP",
        "badge_manual": "Nexus / ZIP",
        "status_installed": "Установлен",
        "status_not_installed": "Не установлен",
        "btn_pick_zip": ".zip/.7z",
        "btn_page": "↗",
        "tip_pick_zip": "Указать локальный архив .zip / .7z",
        "tip_page": "Открыть страницу мода",
        "tier1": "Открытые лицензии — спасибо авторам за открытость! ♥",
        "tier1_sub": "Авторы разрешили свободно переносить свою работу. Кнопка git копирует ссылку для установки.",
        "tier2": "Без лицензии — все права у авторов",
        "tier2_sub": "Разрешения на перенос нет, но и прямого запрета нет.",
        "tier3": "Авторы против использования вне Skyrim",
        "tier3_sub": "Лицензия добавлена 5 декабря 2026 года: авторы разрешают только Skyrim.",
        "tier4": "Авторы явно запретили портирование",
        "tier4_sub": "Автор попросил не переносить его анимации в другие игры.",
        "tier_imported": "Добавлены вами по ссылке",
        "tier_imported_sub": "Импортированы универсальным импортёром.",
        "btn_git_install": "⎇ git · для установки",
        "btn_git_read": "⎇ git · для ознакомления",
        "btn_nexus_install": "↗ Nexus · для установки",
        "btn_nexus_read": "↗ Nexus · для ознакомления",
        "tip_git_read": "Скопировать ссылку на GitHub",
        "tip_nexus_read": "Скопировать ссылку на Nexus Mods (импорт через «Из архива .zip/.7z»)",
        "tip_move_up": "Выше: при совпадении сцен или анимаций приоритет у пака выше",
        "tip_move_down": "Ниже",
        "tip_remove_pack": "Удалить пак из списка и из папки игры",
        "confirm_remove_title": "Удалить пак?",
        "confirm_remove_body": "Удалить пак «{name}» из списка импортированных, удалить его сцены из папки игры (mods\\OStimGTA\\data\\scenes\\{pid}) и очистить его кэш?",
        "pack_removed": "Пак «{name}» удалён.",
        "link_copied": "Ссылка скопирована: {url}",
        "imp_label": "Импорт по ссылке на GitHub:",
        "imp_do": "Импортировать",
        "imp_archive": "Из архива .zip/.7z…",
        "imp_bad_url": "Это не похоже на ссылку на репозиторий GitHub.",
        "imp_not_found": "Репозиторий {repo} не найден или GitHub недоступен.",
        "imp_not_ostim": "{repo}: в нём нет ни анимаций (.hkx), ни сцен OStim.",
        "imp_base_already": "OStimNG База уже встроена и устанавливается автоматически.",
        "confirm_legacy_title": "Обнаружены паки от прошлой версии",
        "confirm_legacy_body": "В папке OStimGTA найдены уже установленные паки от прошлой версии:\n{packs}\n\nПолная конвертация пересоберёт папку только из базы OStimNG и паков из раздела «Добавлены вами» (старые паки будут заменены — их можно заново импортировать по ссылке или из архива).\n\nЕсли вы хотите просто обновить OStimGTA.asi и сохранить старые паки — нажмите «Нет» и снимите галочку «Переконвертировать с нуля».\n\nПродолжить пересборку?",
        "status_queued": "К установке",
        "status_not_imported": "Не импортирован",
        "summary_fmt": "Паков в установке: {n}  •  ~{scenes:,} сцен",
        "sec_install": "3. Установка и прогресс",
        "btn_install": "Установить / Обновить",
        "btn_cancel": "Отмена",
        "btn_clear_cache": "Очистить кэш ({size})",
        "asi_hash_mismatch": "Ошибка проверки SHA-256 OStimGTA.asi!",
        "status_asi_only_done": "Готово! OStimGTA.asi обновлён (паки уже установлены)",
        "status_asi_only_current": "Готово! OStimGTA.asi уже актуален (паки уже установлены)",
        "status_ready": "Готово. Нажмите «Установить / Обновить».",
        "status_cancelling": "Отмена операции…",
        "status_cancelled": "Установка отменена.",
        "status_done": "Готово! Установлено сцен: {scenes:,} за {sec:.1f} сек.",
        "status_error": "Ошибка: {err}",
        "log_show": "Показать лог ▾",
        "log_hide": "Скрыть лог ▴",
        "confirm_clear_title": "Очистить кэш?",
        "confirm_clear_body": "Удалить все скачанные и распакованные исходники паков из:\n{path}\n\nУже установленные моды в папке mods\\ затронуты не будут.",
        "cache_cleared": "Кэш скачиваний очищен.",
        "err_no_mods_dir": "Укажите корректную папку модов.",
        "dl_status": "Скачивание {name}: {done:.1f} / {tot} ({speed:.1f} МБ/с)",
        "dl_status_unk": "Скачивание {name}: {done:.1f} МБ ({speed:.1f} МБ/с)",
        "extract_status": "Распаковка {name}: {cur} / {tot}",
        "convert_status": "Конвертация: {msg}",
        "select_archive_title": "Выберите архив .zip или .7z для пака {pack}",
        "select_mods_title": "Выберите папку mods (VODKA / Larp / VIctory)",
        "done_dialog_title": "Установка завершена",
        "done_dialog_body": "OStimGTA успешно установлен!\n\nПапка: {out}\nСцен: {scenes:,}\nВремя: {sec:.1f} сек.",
    },
    "en": {
        "subtitle": "Animation Pack Installer & Manager for GTA (VODKA / Larp / VIctory)",
        "lang_btn": "RU",
        "sec_mods": "1. Mods Folder (ViceHook mods\\ or VISE plugins\\)",
        "browse": "Browse…",
        "open_folder": "Open Folder",
        "vh_found": "ViceHook.dll found",
        "vise_found": "VISE + ViceHook.dll found",
        "vh_missing": "ViceHook.dll / VISE not found",
        "vh_download": "Download ViceHook ↗",
        "asi_install_cb": "Install / update OStimGTA.asi",
        "asi_checking": "Checking for OStimGTA.asi updates…",
        "asi_gh_available": "Available v{ver} (GitHub)",
        "asi_gh_current": "Up to date v{ver} (GitHub)",
        "asi_local_only": "GitHub unreachable — bundled OStimGTA.asi will be used",
        "asi_unavailable": "GitHub unreachable and no bundled OStimGTA.asi",
        "asi_found_in_mods": "OStimGTA.asi is already in mods folder",
        "reconvert_cb": "Re-convert from scratch",
        "sec_packs": "2. Animation Packs",
        "preset_base": "Base (1-Click, ~10s)",
        "preset_rec": "Recommended",
        "preset_all": "Select All GitHub Packs",
        "col_pack": "Pack",
        "col_scenes": "Scenes",
        "col_anims": "Animations",
        "col_size": "Size",
        "col_source": "Source",
        "col_status": "Status",
        "badge_gh": "GitHub 1-Click",
        "badge_local": "Local ZIP",
        "badge_manual": "Nexus / ZIP",
        "status_installed": "Installed",
        "status_not_installed": "Not installed",
        "btn_pick_zip": ".zip/.7z",
        "btn_page": "↗",
        "tip_pick_zip": "Pick a local .zip / .7z archive",
        "tip_page": "Open mod page in browser",
        "tier1": "Open licences — thank you to the authors for being open! ♥",
        "tier1_sub": "The authors allow their work to be ported freely. The git button copies the link for installing.",
        "tier2": "No licence — all rights stay with the authors",
        "tier2_sub": "No permission to port, but no explicit ban either.",
        "tier3": "Authors object to use outside Skyrim",
        "tier3_sub": "Licence added on 5 December 2026: the authors allow Skyrim only.",
        "tier4": "Authors explicitly forbid porting",
        "tier4_sub": "The author asked not to port his animations to other games.",
        "tier_imported": "Added by you via link",
        "tier_imported_sub": "Imported with the universal importer.",
        "btn_git_install": "⎇ git · to install",
        "btn_git_read": "⎇ git · to read",
        "btn_nexus_install": "↗ Nexus · to install",
        "btn_nexus_read": "↗ Nexus · to read",
        "tip_git_read": "Copy the GitHub link",
        "tip_nexus_read": "Copy the Nexus Mods link (import via 'From a .zip/.7z archive…')",
        "tip_move_up": "Up: when scenes or animations overlap, the pack higher in the list wins",
        "tip_move_down": "Down",
        "tip_remove_pack": "Remove pack from list and game folder",
        "confirm_remove_title": "Remove pack?",
        "confirm_remove_body": "Remove \"{name}\" from your imported list, delete its scenes from the game folder (mods\\OStimGTA\\data\\scenes\\{pid}), and clear its download cache?",
        "pack_removed": "Pack \"{name}\" removed.",
        "link_copied": "Link copied: {url}",
        "imp_label": "Import from a GitHub link:",
        "imp_do": "Import",
        "imp_archive": "From a .zip/.7z archive…",
        "imp_bad_url": "That does not look like a GitHub repository link.",
        "imp_not_found": "Repository {repo} not found, or GitHub is unreachable.",
        "imp_not_ostim": "{repo}: no animations (.hkx) and no OStim scenes in it.",
        "imp_base_already": "OStimNG Base is already built in and installed automatically.",
        "confirm_legacy_title": "Existing packs from previous version",
        "confirm_legacy_body": "Packs from a previous installation were found in OStimGTA:\n{packs}\n\nA full conversion rebuilds the folder using only OStimNG Base and packs listed under \"Added by you\" (older packs will be replaced — you can re-import them via link or archive).\n\nTo just update OStimGTA.asi and keep your existing packs, click No and uncheck \"Re-convert from scratch\".\n\nContinue rebuilding?",
        "status_queued": "Queued",
        "status_not_imported": "Not imported",
        "summary_fmt": "Packs in the install: {n}  •  ~{scenes:,} scenes",
        "sec_install": "3. Install & Progress",
        "btn_install": "Install / Update",
        "btn_cancel": "Cancel",
        "btn_clear_cache": "Clear Cache ({size})",
        "asi_hash_mismatch": "OStimGTA.asi SHA-256 verification failed!",
        "status_asi_only_done": "Done! OStimGTA.asi updated (packs already installed)",
        "status_asi_only_current": "Done! OStimGTA.asi is already up to date (packs already installed)",
        "status_ready": "Ready. Click Install / Update.",
        "status_cancelling": "Cancelling…",
        "status_cancelled": "Installation cancelled.",
        "status_done": "Done! Installed {scenes:,} scenes in {sec:.1f}s.",
        "status_error": "Error: {err}",
        "log_show": "Show Log ▾",
        "log_hide": "Hide Log ▴",
        "confirm_clear_title": "Clear Download Cache?",
        "confirm_clear_body": "Delete all cached downloads and extracted source archives from:\n{path}\n\nInstalled files in your mods\\ folder will NOT be touched.",
        "cache_cleared": "Download cache cleared.",
        "err_no_mods_dir": "Please specify a valid mods folder.",
        "dl_status": "Downloading {name}: {done:.1f} / {tot} ({speed:.1f} MB/s)",
        "dl_status_unk": "Downloading {name}: {done:.1f} MB ({speed:.1f} MB/s)",
        "extract_status": "Extracting {name}: {cur} / {tot}",
        "convert_status": "Converting: {msg}",
        "select_archive_title": "Select .zip or .7z archive for {pack}",
        "select_mods_title": "Select mods folder (VODKA / Larp / VIctory)",
        "done_dialog_title": "Installation Complete",
        "done_dialog_body": "OStimGTA installed successfully!\n\nFolder: {out}\nScenes: {scenes:,}\nTime: {sec:.1f}s",
    },
}


# ---------------------------------------------------------------------------
# System / Path / Cache / Archive Utilities
# ---------------------------------------------------------------------------

def detect_default_language() -> str:
    """Auto-detect Russian vs English from Windows UI language / Python locale."""
    if sys.platform == "win32":
        try:
            lang_id = ctypes.windll.kernel32.GetUserDefaultUILanguage()
            # Primary language ID 0x19 = LANG_RUSSIAN
            if (lang_id & 0x3FF) == 0x19:
                return "ru"
        except Exception:
            pass
    try:
        loc = (locale.getlocale()[0] or "").lower()
        if loc.startswith("ru"):
            return "ru"
    except Exception:
        pass
    return "en"


def enable_windows_dpi_awareness() -> None:
    if sys.platform != "win32":
        return
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)  # PROCESS_SYSTEM_DPI_AWARE
    except Exception:
        try:
            ctypes.windll.user32.SetProcessDPIAware()
        except Exception:
            pass


def apply_dark_titlebar(root: tk.Tk) -> None:
    """Enable Windows 10/11 dark window titlebar (best-effort)."""
    if sys.platform != "win32":
        return
    try:
        root.update_idletasks()
        hwnd = ctypes.windll.user32.GetParent(root.winfo_id())
        val = ctypes.c_int(1)
        # DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win11 / Win10 20H1+)
        ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd, 20, ctypes.byref(val), ctypes.sizeof(val))
    except Exception:
        pass


class DarkDialogs:
    """Message boxes drawn in the installer's own style (replaces the native Windows ones)."""

    @staticmethod
    def _show(title: str, message: str, kind: str, buttons: Tuple[Tuple[str, object], ...]) -> object:
        root = tk._default_root  # type: ignore[attr-defined]
        win = tk.Toplevel(root, bg=BG_CARD)
        win.withdraw()
        win.title(title)
        win.resizable(False, False)
        win.transient(root)
        win.configure(highlightbackground=BORDER, highlightthickness=1)
        color = {"info": COLOR_GREEN, "error": COLOR_RED, "warning": ACCENT, "question": ACCENT}[kind]
        tk.Frame(win, bg=color, height=3).pack(fill="x")
        body = tk.Frame(win, bg=BG_CARD, padx=22, pady=18)
        body.pack(fill="both", expand=True)
        tk.Label(body, text=title, bg=BG_CARD, fg=color, font=("Segoe UI", 11, "bold"), anchor="w").pack(fill="x")
        tk.Label(body, text=message, bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI", 9), anchor="w",
                 justify="left", wraplength=460).pack(fill="x", pady=(8, 16))
        row = tk.Frame(body, bg=BG_CARD)
        row.pack(fill="x")
        result: List[object] = [buttons[-1][1]]

        def close(val: object) -> None:
            result[0] = val
            win.destroy()

        for i, (label, val) in enumerate(reversed(buttons)):
            primary = i == 0
            b = tk.Button(row, text=label, command=lambda v=val: close(v), relief="flat", bd=0, cursor="hand2",
                          bg=ACCENT if primary else BG_CARD_ALT, fg="#FFFFFF" if primary else TEXT_PRIMARY,
                          activebackground=ACCENT_HOVER if primary else "#30364D", activeforeground="#FFFFFF",
                          font=("Segoe UI", 9, "bold" if primary else "normal"), padx=18, pady=5)
            b.pack(side="right", padx=(8, 0))
            if primary:
                b.focus_set()
        win.bind("<Return>", lambda _e: close(buttons[-1][1]))  # Enter = the highlighted (safe) button
        win.bind("<Escape>", lambda _e: close(buttons[-1][1]))
        win.protocol("WM_DELETE_WINDOW", lambda: close(buttons[-1][1]))
        win.update_idletasks()
        try:
            x = root.winfo_rootx() + (root.winfo_width() - win.winfo_reqwidth()) // 2
            y = root.winfo_rooty() + (root.winfo_height() - win.winfo_reqheight()) // 3
            win.geometry(f"+{max(0, x)}+{max(0, y)}")
        except Exception:
            pass
        win.deiconify()
        apply_dark_titlebar(win)  # type: ignore[arg-type]
        win.grab_set()
        win.wait_window()
        return result[0]

    @classmethod
    def showinfo(cls, title: str, message: str, **_k) -> str:
        cls._show(title, message, "info", (("OK", "ok"),))
        return "ok"

    @classmethod
    def showerror(cls, title: str, message: str, **_k) -> str:
        cls._show(title, message, "error", (("OK", "ok"),))
        return "ok"

    @classmethod
    def showwarning(cls, title: str, message: str, **_k) -> str:
        cls._show(title, message, "warning", (("OK", "ok"),))
        return "ok"

    @classmethod
    def askyesno(cls, title: str, message: str, **_k) -> bool:
        ru = any("\u0400" <= ch <= "\u04FF" for ch in message + title)
        return bool(cls._show(title, message, "question",
                              (("Да" if ru else "Yes", True), ("Нет" if ru else "No", False))))


messagebox = DarkDialogs  # every dialog in the installer uses the app's style


def get_app_dir() -> str:
    """Directory containing the running .exe (frozen) or project root (dev)."""
    if getattr(sys, "frozen", False):
        return os.path.dirname(os.path.abspath(sys.executable))
    return os.path.dirname(os.path.abspath(__file__))


def to_long_path(path: str) -> str:
    """Add the \\\\?\\ prefix so Windows accepts paths over 259 characters even when the
    LongPathsEnabled registry setting is off (its default). No-op on other systems."""
    if os.name != "nt":
        return path
    path = os.path.abspath(path)
    if path.startswith("\\\\?\\"):
        return path
    if path.startswith("\\\\"):
        return "\\\\?\\UNC\\" + path[2:]
    return "\\\\?\\" + path


def display_path(path: str) -> str:
    """Undo to_long_path() for text shown to the user."""
    if path.startswith("\\\\?\\UNC\\"):
        return "\\\\" + path[8:]
    return path[4:] if path.startswith("\\\\?\\") else path


def get_cache_root() -> str:
    # Packs nest deeply (some unpack to 270+ characters), so everything under the cache uses long paths.
    local_app = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return to_long_path(os.path.join(local_app, "OStimGTA_Installer", "cache"))


def detect_default_mods_dir() -> str:
    """Auto-detect VODKA / Larp / VIctory mods folder."""
    larp_env = os.environ.get("LARP_MODS_DIR", "").strip()
    if larp_env and os.path.isdir(larp_env):
        return os.path.abspath(larp_env)

    local_app = os.environ.get("LOCALAPPDATA", "")
    vodka_mods = os.path.join(local_app, "VODKA", "mods") if local_app else ""
    if vodka_mods and os.path.isdir(vodka_mods):
        return os.path.abspath(vodka_mods)

    app_dir = get_app_dir()
    for base in (app_dir, os.path.dirname(app_dir)):
        cand = os.path.join(base, "mods")
        if os.path.isdir(cand):
            return os.path.abspath(cand)

    return os.path.abspath(vodka_mods) if vodka_mods else os.path.join(app_dir, "mods")


def find_app_icon() -> Optional[str]:
    """Locate ostim_icon.ico in PyInstaller _MEIPASS bundle or next to launcher."""
    candidates: List[str] = []
    meipass = getattr(sys, "_MEIPASS", None)
    if meipass:
        candidates.append(os.path.join(meipass, "ostim_icon.ico"))
    candidates.append(os.path.join(get_app_dir(), "ostim_icon.ico"))
    candidates.append(os.path.join(SCRIPT_DIR, "ostim_icon.ico"))
    for c in candidates:
        if os.path.isfile(c):
            return os.path.abspath(c)
    return None


def find_bundled_asi() -> Optional[str]:
    """Locate OStimGTA.asi next to the launcher .exe (or in repo dist/build)."""
    app_dir = get_app_dir()
    candidates = [
        os.path.join(app_dir, "OStimGTA.asi"),
        os.path.join(os.path.dirname(app_dir), "OStimGTA.asi"),
        os.path.join(os.path.dirname(app_dir), "dist", "OStimGTA.asi"),
        os.path.join(os.path.dirname(app_dir), "build", "Release", "OStimGTA.asi"),
    ]
    for c in candidates:
        if os.path.isfile(c):
            return os.path.abspath(c)
    return None


def compute_file_sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(131072)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def compute_dir_size(path: str) -> int:
    total = 0
    if not os.path.isdir(path):
        return 0
    for root_d, _, files in os.walk(path):
        for fn in files:
            try:
                total += os.path.getsize(os.path.join(root_d, fn))
            except OSError:
                pass
    return total


def format_size(num_bytes: int) -> str:
    if num_bytes < 1024 * 1024:
        return f"{num_bytes / 1024:.0f} KB"
    if num_bytes < 1024 * 1024 * 1024:
        return f"{num_bytes / (1024 * 1024):.0f} MB"
    return f"{num_bytes / (1024 * 1024 * 1024):.2f} GB"


def is_pack_installed(mods_dir: str, pack_id: str) -> bool:
    scene_dir = os.path.join(mods_dir, "OStimGTA", "data", "scenes", pack_id)
    if not os.path.isdir(scene_dir):
        return False
    for _, _, files in os.walk(scene_dir):
        for fn in files:
            if fn.lower().endswith(".json"):
                return True
    return False


def get_installed_packs(mods_dir: str) -> Set[str]:
    """Packs present in <mods>/OStimGTA/data/scenes/ (only if animations/manifest.json exists)."""
    if not mods_dir:
        return set()
    out_dir = os.path.join(mods_dir, "OStimGTA")
    if not os.path.isfile(os.path.join(out_dir, "animations", "manifest.json")):
        return set()
    scenes_root = os.path.join(out_dir, "data", "scenes")
    if not os.path.isdir(scenes_root):
        return set()
    found: Set[str] = set()
    try:
        for entry in os.listdir(scenes_root):
            if entry in PACK_BY_ID and is_pack_installed(mods_dir, entry):
                found.add(entry)
    except OSError:
        pass
    return found


def _http_get_bytes(url: str, timeout: float) -> bytes:
    headers = {"User-Agent": USER_AGENT, "Accept": "application/vnd.github+json"}
    if requests is not None:
        r = requests.get(url, headers=headers, timeout=timeout, allow_redirects=True)
        r.raise_for_status()
        return r.content
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.read()


def fetch_ostimgta_release(timeout: float = 4.0) -> Optional[Dict[str, object]]:
    """Query GitHub latest OStimGTA release: tag, OStimGTA.asi URL and expected SHA-256.

    Returns None if GitHub is unreachable; dict with asi_url=None if no .asi asset.
    """
    try:
        data = json.loads(_http_get_bytes(OSTIMGTA_RELEASES_API, timeout).decode("utf-8", errors="replace"))
    except Exception:
        return None
    tag = str(data.get("tag_name") or "")
    info: Dict[str, object] = {
        "tag": tag,
        "version": tag.lstrip("vV"),
        "asi_url": None,
        "asi_size": None,
        "asi_sha256": None,
    }
    sums_url: Optional[str] = None
    for asset in data.get("assets", []) or []:
        name = str(asset.get("name", ""))
        if name.lower() == ASI_NAME.lower():
            info["asi_url"] = asset.get("browser_download_url")
            info["asi_size"] = asset.get("size")
            digest = str(asset.get("digest") or "")
            if digest.lower().startswith("sha256:"):
                info["asi_sha256"] = digest.split(":", 1)[1].strip().lower()
        elif name.lower() == "sha256sums.txt":
            sums_url = asset.get("browser_download_url")
    if sums_url and info["asi_url"]:
        try:
            txt = _http_get_bytes(str(sums_url), timeout).decode("utf-8", errors="replace")
            for line in txt.splitlines():
                parts = line.strip().split()
                if len(parts) >= 2 and parts[-1].lstrip("*").lower() == ASI_NAME.lower():
                    h = parts[0].lower()
                    if len(h) == 64:
                        info["asi_sha256"] = h
                    break
        except Exception:
            pass
    return info


def resolve_github_release_url(item: DownloadItem, log_cb: Callable[[str], None]) -> str:
    """Query GitHub latest release API for the newest asset URL; fallback to verified pinned URL."""
    if not item.github_release_repo:
        return item.url
    api_url = f"https://api.github.com/repos/{item.github_release_repo}/releases/latest"
    try:
        if requests is not None:
            r = requests.get(api_url, headers={"User-Agent": USER_AGENT}, timeout=8)
            if r.status_code == 200:
                data = r.json()
                for asset in data.get("assets", []):
                    name = str(asset.get("name", ""))
                    if not name.lower().endswith(".zip"):
                        continue
                    if item.asset_substring and item.asset_substring.lower() not in name.lower():
                        continue
                    dl_url = asset.get("browser_download_url")
                    if dl_url:
                        return str(dl_url)
        else:
            req = urllib.request.Request(api_url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=8) as resp:
                if resp.status == 200:
                    data = json.loads(resp.read().decode("utf-8", errors="replace"))
                    for asset in data.get("assets", []):
                        name = str(asset.get("name", ""))
                        if not name.lower().endswith(".zip"):
                            continue
                        if item.asset_substring and item.asset_substring.lower() not in name.lower():
                            continue
                        dl_url = asset.get("browser_download_url")
                        if dl_url:
                            return str(dl_url)
    except Exception as exc:
        log_cb(f"  [Info] GitHub API lookup skipped ({exc}); using verified release URL.")
    return item.url


def download_file_stream(
    url: str,
    dst_path: str,
    progress_cb: Callable[[int, Optional[int], float], None],
    cancel_event: threading.Event,
) -> None:
    """Download URL to dst_path atomically via .part file with live speed & cancel support."""
    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    part_path = dst_path + ".part"
    if os.path.exists(part_path):
        try:
            os.remove(part_path)
        except OSError:
            pass

    t0 = time.perf_counter()
    downloaded = 0
    total_size: Optional[int] = None
    last_cb = 0.0

    try:
        if requests is not None:
            with requests.get(
                url,
                headers={"User-Agent": USER_AGENT},
                stream=True,
                allow_redirects=True,
                timeout=(15, 60),
            ) as resp:
                resp.raise_for_status()
                cl = resp.headers.get("Content-Length")
                if cl and cl.isdigit():
                    total_size = int(cl)
                with open(part_path, "wb") as f:
                    for chunk in resp.iter_content(chunk_size=131072):
                        if cancel_event.is_set():
                            raise convert_ostim.ConversionCancelled("Download cancelled")
                        if not chunk:
                            continue
                        f.write(chunk)
                        downloaded += len(chunk)
                        now = time.perf_counter()
                        if now - last_cb >= 0.12:
                            last_cb = now
                            speed_mbs = (downloaded / (1024 * 1024)) / max(now - t0, 0.01)
                            progress_cb(downloaded, total_size, speed_mbs)
        else:
            req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=60) as resp:
                cl = resp.headers.get("Content-Length")
                if cl and cl.isdigit():
                    total_size = int(cl)
                with open(part_path, "wb") as f:
                    while True:
                        if cancel_event.is_set():
                            raise convert_ostim.ConversionCancelled("Download cancelled")
                        chunk = resp.read(131072)
                        if not chunk:
                            break
                        f.write(chunk)
                        downloaded += len(chunk)
                        now = time.perf_counter()
                        if now - last_cb >= 0.12:
                            last_cb = now
                            speed_mbs = (downloaded / (1024 * 1024)) / max(now - t0, 0.01)
                            progress_cb(downloaded, total_size, speed_mbs)

        speed_mbs = (downloaded / (1024 * 1024)) / max(time.perf_counter() - t0, 0.01)
        progress_cb(downloaded, total_size, speed_mbs)
        os.replace(part_path, dst_path)
    except Exception:
        if os.path.exists(part_path):
            try:
                os.remove(part_path)
            except OSError:
                pass
        raise


def find_7z_executable() -> Optional[str]:
    found = shutil.which("7z") or shutil.which("7za")
    if found:
        return found
    for cand in (
        r"C:\Program Files\7-Zip\7z.exe",
        r"C:\Program Files (x86)\7-Zip\7z.exe",
    ):
        if os.path.isfile(cand):
            return cand
    return None


def extract_archive(
    archive_path: str,
    dest_dir: str,
    progress_cb: Callable[[int, int], None],
    cancel_event: threading.Event,
) -> None:
    """Extract .zip (stdlib zipfile) or .7z (py7zr -> 7z.exe fallback) safely."""
    os.makedirs(dest_dir, exist_ok=True)
    ext = os.path.splitext(archive_path)[1].lower()

    if ext == ".zip":
        dest_abs = os.path.abspath(dest_dir)
        with zipfile.ZipFile(archive_path, "r") as zf:
            infos = zf.infolist()
            total = max(1, len(infos))
            last_cb = 0.0
            for idx, info in enumerate(infos, 1):
                if cancel_event.is_set():
                    raise convert_ostim.ConversionCancelled("Extraction cancelled")
                # Zip-slip protection
                target_path = os.path.abspath(os.path.join(dest_abs, info.filename))
                if not target_path.startswith(dest_abs + os.sep) and target_path != dest_abs:
                    continue
                zf.extract(info, dest_abs)
                now = time.perf_counter()
                if now - last_cb >= 0.12 or idx == total:
                    last_cb = now
                    progress_cb(idx, total)
        return

    if ext == ".7z":
        try:
            import py7zr  # type: ignore

            progress_cb(0, 1)
            with py7zr.SevenZipFile(archive_path, mode="r") as z7:
                z7.extractall(path=dest_dir)
            progress_cb(1, 1)
            return
        except ImportError:
            pass

        seven_z = find_7z_executable()
        if seven_z:
            progress_cb(0, 1)
            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            res = subprocess.run(
                [seven_z, "x", "-y", f"-o{dest_dir}", archive_path],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                creationflags=creationflags,
            )
            if res.returncode != 0:
                raise RuntimeError(f"7z.exe failed (code {res.returncode}): {res.stdout[-400:]}")
            progress_cb(1, 1)
            return

        raise RuntimeError(
            "Cannot extract .7z archive: install 7-Zip (7z.exe) or py7zr, or re-pack as .zip."
        )

    raise RuntimeError(f"Unsupported archive format: {ext} (expected .zip or .7z)")


def find_ostimng_data_dir(base_cache_dir: str) -> Optional[str]:
    """Locate OStimNG/data containing meshes/actors/character/animations/OStim."""
    marker = os.path.join("meshes", "actors", "character", "animations", "OStim")
    candidates = [
        os.path.join(base_cache_dir, "OStimNG-main", "data"),
        os.path.join(base_cache_dir, "data"),
        base_cache_dir,
    ]
    if os.path.isdir(base_cache_dir):
        for entry in sorted(os.listdir(base_cache_dir)):
            sub = os.path.join(base_cache_dir, entry)
            if os.path.isdir(sub):
                candidates.append(os.path.join(sub, "data"))
                candidates.append(sub)
    for c in candidates:
        if os.path.isdir(os.path.join(c, marker)):
            return c
    return None


# ---------------------------------------------------------------------------
# Tkinter Tooltip Helper
# ---------------------------------------------------------------------------

class ToolTip:
    def __init__(self, widget: tk.Widget, text_fn: Callable[[], str]) -> None:
        self.widget = widget
        self.text_fn = text_fn
        self.tip_win: Optional[tk.Toplevel] = None
        widget.bind("<Enter>", self._show, add="+")
        widget.bind("<Leave>", self._hide, add="+")

    def _show(self, _event=None) -> None:
        txt = self.text_fn()
        if not txt or self.tip_win is not None:
            return
        x = self.widget.winfo_rootx() + 12
        y = self.widget.winfo_rooty() + self.widget.winfo_height() + 6
        tw = tk.Toplevel(self.widget)
        tw.wm_overrideredirect(True)
        tw.wm_geometry(f"+{x}+{y}")
        lbl = tk.Label(
            tw,
            text=txt,
            background=BG_CARD_ALT,
            foreground=TEXT_PRIMARY,
            relief="solid",
            borderwidth=1,
            padx=8,
            pady=4,
            font=("Segoe UI", 9),
        )
        lbl.pack()
        self.tip_win = tw

    def _hide(self, _event=None) -> None:
        if self.tip_win is not None:
            self.tip_win.destroy()
            self.tip_win = None


# ---------------------------------------------------------------------------
# Main GUI Application
# ---------------------------------------------------------------------------

class OStimLauncherApp:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        self.lang = detect_default_language()
        self.cache_root = get_cache_root()
        self.bundled_asi = find_bundled_asi()
        self.gh_release: Optional[Dict[str, object]] = None
        self.gh_check_done = False

        self.is_running = False
        self.cancel_event = threading.Event()
        self.ui_queue: "queue.Queue[Tuple[str, object]]" = queue.Queue()
        self.log_visible = False

        # Pack state
        self.pack_vars: Dict[str, tk.BooleanVar] = {}
        self.local_archives: Dict[str, str] = {}   # pack_id -> custom .zip/.7z path
        self.pack_row_widgets: Dict[str, Dict[str, tk.Widget]] = {}
        self.imported: Set[str] = {p.pack_id for p in PACK_CATALOG if p.required or p.generic}
        self.import_var = tk.StringVar(value="")
        self.import_busy = False
        for _r in load_imported_packs():
            if _r.get("archive"):
                self.local_archives[str(_r["pack_id"])] = str(_r["archive"])

        self.mods_dir_var = tk.StringVar(value=detect_default_mods_dir())
        self.install_asi_var = tk.BooleanVar(value=True)
        self.reconvert_var = tk.BooleanVar(value=False)
        self.status_var = tk.StringVar(value="")
        self.progress_var = tk.DoubleVar(value=0.0)

        self._setup_window()
        self._setup_styles()
        self._build_ui()
        self._install_edit_shortcuts()
        self._sync_packs_from_mods_dir(fallback_preset="base")
        self._refresh_texts()
        self._refresh_env_indicators()
        self._refresh_pack_statuses()
        self._refresh_cache_button()

        self.mods_dir_var.trace_add("write", lambda *_: self._on_mods_dir_changed())
        self.root.after(80, self._poll_ui_queue)
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)

        # Background GitHub release check (4s timeout)
        threading.Thread(target=self._bg_check_github_release, daemon=True).start()

    def tr(self, key: str, **kwargs) -> str:
        s = STRINGS[self.lang].get(key, key)
        return s.format(**kwargs) if kwargs else s

    def _setup_window(self) -> None:
        self.root.title(f"{APP_TITLE} v{APP_VERSION}")
        self.root.configure(bg=BG_MAIN)
        self.root.geometry("980x820")
        self.root.minsize(840, 620)
        icon_path = find_app_icon()
        if icon_path:
            try:
                self.root.iconbitmap(default=icon_path)
            except Exception:
                pass
        apply_dark_titlebar(self.root)

    def _setup_styles(self) -> None:
        style = ttk.Style(self.root)
        try:
            style.theme_use("clam")
        except Exception:
            pass

        style.configure("Dark.TFrame", background=BG_MAIN)
        style.configure("Card.TFrame", background=BG_CARD)
        style.configure(
            "OStim.Horizontal.TProgressbar",
            troughcolor=BG_INPUT,
            background=ACCENT,
            bordercolor=BORDER,
            lightcolor=ACCENT,
            darkcolor=ACCENT,
            thickness=12,
        )
        style.configure(
            "Dark.Vertical.TScrollbar",
            background="#30364D",
            troughcolor=BG_INPUT,
            bordercolor=BG_INPUT,
            lightcolor="#30364D",
            darkcolor="#30364D",
            arrowcolor=TEXT_SECONDARY,
            gripcount=0,
            relief="flat",
            arrowsize=12,
        )
        style.map(
            "Dark.Vertical.TScrollbar",
            background=[("pressed", "#4A5170"), ("active", "#3B4260"), ("disabled", BG_INPUT)],
            lightcolor=[("pressed", "#4A5170"), ("active", "#3B4260"), ("disabled", BG_INPUT)],
            darkcolor=[("pressed", "#4A5170"), ("active", "#3B4260"), ("disabled", BG_INPUT)],
            arrowcolor=[("disabled", BG_INPUT)],
        )

    def _make_btn(
        self,
        parent: tk.Widget,
        text: str,
        command: Callable[[], None],
        accent: bool = False,
        small: bool = False,
        fg: Optional[str] = None,
    ) -> tk.Button:
        bg = ACCENT if accent else BG_CARD_ALT
        bg_hover = ACCENT_HOVER if accent else "#30364D"
        fg_col = "#FFFFFF" if accent else (fg or TEXT_PRIMARY)
        pad_x = 16 if accent else (8 if small else 12)
        pad_y = 9 if accent else (3 if small else 5)
        font = ("Segoe UI Semibold", 10) if accent else ("Segoe UI", 9 if small else 9)

        btn = tk.Button(
            parent,
            text=text,
            command=command,
            bg=bg,
            fg=fg_col,
            activebackground=bg_hover,
            activeforeground="#FFFFFF",
            disabledforeground=TEXT_SECONDARY,
            relief="flat",
            bd=0,
            padx=pad_x,
            pady=pad_y,
            cursor="hand2",
            font=font,
        )

        def on_enter(_e):
            if btn["state"] != "disabled":
                btn.configure(bg=bg_hover)

        def on_leave(_e):
            if btn["state"] != "disabled":
                btn.configure(bg=bg)

        btn.bind("<Enter>", on_enter, add="+")
        btn.bind("<Leave>", on_leave, add="+")
        return btn

    def _build_ui(self) -> None:
        outer = tk.Frame(self.root, bg=BG_MAIN, padx=18, pady=14)
        outer.pack(fill="both", expand=True)

        # ---- Header ----
        hdr = tk.Frame(outer, bg=BG_MAIN)
        hdr.pack(fill="x", pady=(0, 12))

        title_box = tk.Frame(hdr, bg=BG_MAIN)
        title_box.pack(side="left", fill="x", expand=True)

        title_row = tk.Frame(title_box, bg=BG_MAIN)
        title_row.pack(anchor="w")
        tk.Label(
            title_row,
            text="OStim",
            bg=BG_MAIN,
            fg=ACCENT,
            font=("Segoe UI", 18, "bold"),
        ).pack(side="left")
        tk.Label(
            title_row,
            text="GTA",
            bg=BG_MAIN,
            fg=TEXT_PRIMARY,
            font=("Segoe UI", 18, "bold"),
        ).pack(side="left")
        tk.Label(
            title_row,
            text=f"  v{APP_VERSION}",
            bg=BG_MAIN,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 10),
        ).pack(side="left", pady=(6, 0))

        self.lbl_subtitle = tk.Label(
            title_box,
            text="",
            bg=BG_MAIN,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 9),
        )
        self.lbl_subtitle.pack(anchor="w")

        self.btn_lang = self._make_btn(hdr, "EN", self._toggle_lang, small=True)
        self.btn_lang.pack(side="right", anchor="n", pady=4)

        # ---- Section 1: Mods Folder ----
        card1 = tk.Frame(outer, bg=BG_CARD, highlightbackground=BORDER, highlightthickness=1, padx=14, pady=10)
        card1.pack(fill="x", pady=(0, 10))

        self.lbl_sec1 = tk.Label(card1, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI Semibold", 10))
        self.lbl_sec1.pack(anchor="w", pady=(0, 6))

        path_row = tk.Frame(card1, bg=BG_CARD)
        path_row.pack(fill="x")

        self.ent_mods = tk.Entry(
            path_row,
            textvariable=self.mods_dir_var,
            bg=BG_INPUT,
            fg=TEXT_PRIMARY,
            insertbackground=TEXT_PRIMARY,
            relief="flat",
            highlightbackground=BORDER,
            highlightcolor=ACCENT,
            highlightthickness=1,
            font=("Segoe UI", 10),
            disabledbackground=BG_INPUT, disabledforeground=TEXT_SECONDARY, readonlybackground=BG_INPUT
        )
        self.ent_mods.pack(side="left", fill="x", expand=True, ipady=5, padx=(0, 8))

        self.btn_browse = self._make_btn(path_row, "", self._browse_mods_dir)
        self.btn_browse.pack(side="left", padx=(0, 6))

        self.btn_open_mods = self._make_btn(path_row, "", self._open_mods_dir)
        self.btn_open_mods.pack(side="left")

        # Indicators row (ViceHook + OStimGTA.asi)
        ind_row = tk.Frame(card1, bg=BG_CARD)
        ind_row.pack(fill="x", pady=(8, 0))

        self.lbl_vh_dot = tk.Label(ind_row, text="●", bg=BG_CARD, fg=COLOR_AMBER, font=("Segoe UI", 10))
        self.lbl_vh_dot.pack(side="left")
        self.lbl_vh_text = tk.Label(ind_row, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9))
        self.lbl_vh_text.pack(side="left", padx=(4, 8))

        self.lbl_vh_link = tk.Label(
            ind_row,
            text="",
            bg=BG_CARD,
            fg=COLOR_CYAN,
            cursor="hand2",
            font=("Segoe UI", 9, "underline"),
        )
        self.lbl_vh_link.bind("<Button-1>", lambda _e: webbrowser.open(VICEHOOK_RELEASES_URL))
        self.lbl_vh_link.pack(side="left", padx=(0, 18))

        # ASI checkbox + live GitHub/local status
        asi_box = tk.Frame(ind_row, bg=BG_CARD)
        asi_box.pack(side="right")

        self.chk_asi = tk.Checkbutton(
            asi_box,
            text="",
            variable=self.install_asi_var,
            bg=BG_CARD,
            fg=TEXT_PRIMARY,
            selectcolor=BG_INPUT,
            activebackground=BG_CARD,
            activeforeground=TEXT_PRIMARY,
            font=("Segoe UI", 9),
        )
        self.chk_asi.pack(side="left", padx=(0, 8))

        self.lbl_asi_status = tk.Label(asi_box, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9))
        self.lbl_asi_status.pack(side="left")

        # ---- Section 2: Animation Packs ----
        card2 = tk.Frame(outer, bg=BG_CARD, highlightbackground=BORDER, highlightthickness=1, padx=14, pady=10)
        card2.pack(fill="both", expand=True, pady=(0, 10))

        sec2_top = tk.Frame(card2, bg=BG_CARD)
        sec2_top.pack(fill="x", pady=(0, 8))

        self.lbl_sec2 = tk.Label(sec2_top, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI Semibold", 10))
        self.lbl_sec2.pack(side="left")

        preset_box = tk.Frame(sec2_top, bg=BG_CARD)  # presets hidden: packs are added through the importer
        self.btn_preset_base = self._make_btn(preset_box, "", lambda: self._apply_preset("base"), small=True)
        self.btn_preset_base.pack(side="left", padx=(0, 6))
        self.btn_preset_rec = self._make_btn(preset_box, "", lambda: self._apply_preset("recommended"), small=True)
        self.btn_preset_rec.pack(side="left", padx=(0, 6))
        self.btn_preset_all = self._make_btn(preset_box, "", lambda: self._apply_preset("all"), small=True)
        self.btn_preset_all.pack(side="left")

        # Universal importer: GitHub link -> check -> import
        imp_row = tk.Frame(card2, bg=BG_CARD)
        imp_row.pack(fill="x", pady=(0, 4))
        self.lbl_imp = tk.Label(imp_row, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI", 9))
        self.lbl_imp.pack(side="left", padx=(0, 8))
        self.ent_import = tk.Entry(
            imp_row, textvariable=self.import_var, bg=BG_INPUT, fg=TEXT_PRIMARY, insertbackground=TEXT_PRIMARY,
            relief="flat", font=("Segoe UI", 9), highlightbackground=BORDER, highlightthickness=1,
            disabledbackground=BG_INPUT, disabledforeground=TEXT_SECONDARY, readonlybackground=BG_INPUT
        )
        self.ent_import.pack(side="left", fill="x", expand=True, ipady=3)
        self.ent_import.bind("<Return>", lambda _e: self._importer_link())
        self.btn_imp_do = self._make_btn(imp_row, "", self._importer_link, small=True, fg=COLOR_GREEN)
        self.btn_imp_do.pack(side="left", padx=(8, 4))
        self.btn_imp_arch = self._make_btn(imp_row, "", self._importer_archive, small=True)
        self.btn_imp_arch.pack(side="left")
        tk.Frame(card2, bg=BG_CARD, height=6).pack(fill="x")

        # Column captions (fixed, aligned with the row columns)
        hdr = tk.Frame(card2, bg=BG_CARD, padx=9)
        hdr.pack(fill="x", pady=(0, 2))
        tk.Label(hdr, text="", bg=BG_CARD, width=2).pack(side="left")
        self.lbl_col_pack = tk.Label(hdr, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                                     anchor="w")
        self.lbl_col_pack.pack(side="left", fill="x", expand=True)
        tk.Frame(hdr, bg=BG_CARD, width=13).pack(side="right")  # scrollbar
        hdr_git = self._make_btn(hdr, "", lambda: None, small=True)
        hdr_git.configure(width=20, state="disabled", bg=BG_CARD, relief="flat", cursor="arrow")
        hdr_git.pack(side="right")
        self.lbl_col_scenes = tk.Label(hdr, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                                       width=8, anchor="e")
        self.lbl_col_scenes.pack(side="right", padx=(4, 8))
        self.lbl_col_anims = tk.Label(hdr, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                                      width=9, anchor="e")
        self.lbl_col_anims.pack(side="right", padx=(4, 0))

        # Scrollable list container
        list_wrap = tk.Frame(card2, bg=BG_INPUT, highlightbackground=BORDER, highlightthickness=1)
        list_wrap.pack(fill="both", expand=True)

        self.pack_canvas = tk.Canvas(list_wrap, bg=BG_INPUT, highlightthickness=0, bd=0)
        self.pack_scroll = ttk.Scrollbar(
            list_wrap, orient="vertical", command=self.pack_canvas.yview, style="Dark.Vertical.TScrollbar"
        )
        self.pack_inner = tk.Frame(self.pack_canvas, bg=BG_INPUT)

        self.pack_inner.bind("<Configure>", lambda _e: self._fit_pack_scroll())
        self.pack_canvas_win = self.pack_canvas.create_window((0, 0), window=self.pack_inner, anchor="nw")
        self.pack_canvas.configure(yscrollcommand=self.pack_scroll.set)
        def _on_canvas_cfg(e):
            self.pack_canvas.itemconfigure(self.pack_canvas_win, width=e.width)
            self._fit_pack_scroll()

        self.pack_canvas.bind("<Configure>", _on_canvas_cfg)
        self.pack_canvas.pack(side="left", fill="both", expand=True)
        self.pack_scroll.pack(side="right", fill="y")

        # Mouse wheel scrolling inside pack list
        def _on_mousewheel(event):
            if self.pack_inner.winfo_reqheight() <= self.pack_canvas.winfo_height():
                return  # everything fits: nothing to scroll
            self.pack_canvas.yview_scroll(int(-1 * (event.delta / 120)), "units")

        self.pack_canvas.bind("<Enter>", lambda _e: self.root.bind_all("<MouseWheel>", _on_mousewheel))
        self.pack_canvas.bind("<Leave>", lambda _e: self.root.unbind_all("<MouseWheel>"))

        self._build_pack_rows()

        self.lbl_summary = tk.Label(
            card2, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9), anchor="w"
        )
        # summary line hidden: the list itself is the information

        # ---- Section 3: Install, Progress & Collapsible Log ----
        card3 = tk.Frame(outer, bg=BG_CARD, highlightbackground=BORDER, highlightthickness=1, padx=14, pady=10)
        card3.pack(fill="x")

        act_row = tk.Frame(card3, bg=BG_CARD)
        act_row.pack(fill="x")

        self.btn_install = self._make_btn(act_row, "", self._start_install, accent=True)
        self.btn_install.pack(side="left", padx=(0, 8))

        self.btn_cancel = self._make_btn(act_row, "", self._cancel_install, fg=COLOR_RED)
        self.btn_cancel.configure(state="disabled")
        self.btn_cancel.pack(side="left", padx=(0, 10))

        self.chk_reconvert = tk.Checkbutton(
            act_row,
            text="",
            variable=self.reconvert_var,
            bg=BG_CARD,
            fg=TEXT_SECONDARY,
            selectcolor=BG_INPUT,
            activebackground=BG_CARD,
            activeforeground=TEXT_PRIMARY,
            font=("Segoe UI", 9),
            cursor="hand2",
        )
        self.chk_reconvert.pack(side="left", padx=(0, 8))

        self.btn_toggle_log = self._make_btn(act_row, "", self._toggle_log, small=True)
        self.btn_toggle_log.pack(side="right")

        self.btn_clear_cache = self._make_btn(act_row, "", self._clear_cache, small=True)
        self.btn_clear_cache.pack(side="right", padx=(0, 8))

        self.pbar = ttk.Progressbar(
            card3,
            variable=self.progress_var,
            maximum=100.0,
            mode="determinate",
            style="OStim.Horizontal.TProgressbar",
        )
        self.pbar.pack(fill="x", pady=(10, 4))

        self.lbl_status = tk.Label(
            card3,
            textvariable=self.status_var,
            bg=BG_CARD,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 9),
            anchor="w",
        )
        self.lbl_status.pack(fill="x")

        # Collapsible log frame
        self.log_frame = tk.Frame(card3, bg=BG_INPUT, highlightbackground=BORDER, highlightthickness=1)
        self.txt_log = tk.Text(
            self.log_frame,
            height=9,
            bg=BG_INPUT,
            fg="#C9D1D9",
            insertbackground=TEXT_PRIMARY,
            relief="flat",
            font=("Consolas", 8),
            wrap="word",
            state="disabled",
        )
        log_sb = ttk.Scrollbar(
            self.log_frame, orient="vertical", command=self.txt_log.yview, style="Dark.Vertical.TScrollbar"
        )
        self.txt_log.configure(yscrollcommand=log_sb.set)
        self.txt_log.pack(side="left", fill="both", expand=True, padx=4, pady=4)
        log_sb.pack(side="right", fill="y")


    # -----------------------------------------------------------------------
    # Pack list (grouped by licence tier)
    # -----------------------------------------------------------------------

    TIER_COLORS = {1: COLOR_GREEN, 2: COLOR_AMBER, 3: "#F08A4B", 4: COLOR_RED, 0: COLOR_PURPLE}

    def _fit_pack_scroll(self) -> None:
        """Scroll region = exactly the list (never smaller than the view, never above 0)."""
        h = max(self.pack_inner.winfo_reqheight(), self.pack_canvas.winfo_height())
        self.pack_canvas.configure(scrollregion=(0, 0, self.pack_canvas.winfo_width(), h))
        if self.pack_canvas.yview()[0] < 0:
            self.pack_canvas.yview_moveto(0.0)

    def _build_pack_rows(self) -> None:
        for child in list(self.pack_inner.winfo_children()):
            child.destroy()
        self.pack_row_widgets = {}
        groups = [
            (0, "tier_imported", [p for p in PACK_CATALOG if p.generic]),
            (1, "tier1", [p for p in PACK_CATALOG if not p.generic and p.tier == 1]
             + [r for r in REFERENCE_PACKS if r.tier == 1]),
            (2, "tier2", [r for r in REFERENCE_PACKS if r.tier == 2]),
            (3, "tier3", [r for r in REFERENCE_PACKS if r.tier == 3]),
            (4, "tier4", [r for r in REFERENCE_PACKS if r.tier == 4]),
        ]
        idx = 0
        for tier, key, items in groups:
            if not items:
                continue
            col = self.TIER_COLORS[tier]
            head = tk.Frame(self.pack_inner, bg=BG_CARD_ALT, padx=8, pady=5)
            head.pack(fill="x", pady=(6 if idx else 0, 0))
            tk.Frame(head, bg=col, width=4).pack(side="left", fill="y", padx=(0, 8))
            htxt = tk.Frame(head, bg=BG_CARD_ALT)
            htxt.pack(side="left", fill="x", expand=True)
            tk.Label(htxt, text=self.tr(key), bg=BG_CARD_ALT, fg=col, font=("Segoe UI Semibold", 9),
                     anchor="w").pack(fill="x")
            tk.Label(htxt, text=self.tr(key + "_sub"), bg=BG_CARD_ALT, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                     anchor="w", justify="left", wraplength=780).pack(fill="x")
            for it in items:
                self._build_pack_row(it, idx, tier)
                idx += 1

    def _copy_link(self, url: str) -> None:
        self.root.clipboard_clear()
        self.root.clipboard_append(url)
        self.status_var.set(self.tr("link_copied", url=url))

    def _install_edit_shortcuts(self) -> None:
        """Ctrl+V/C/X/A by physical key (Tk ignores them on a Cyrillic layout) + right-click menu in entries."""
        ops = {86: "<<Paste>>", 67: "<<Copy>>", 88: "<<Cut>>"}

        def on_ctrl(event):
            w = event.widget
            if not isinstance(w, tk.Entry) or event.keysym.lower() in ("v", "c", "x", "a"):
                return None  # Latin layout: Tk's own bindings already handle it
            if event.keycode in ops:
                w.event_generate(ops[event.keycode])
                return "break"
            if event.keycode == 65:
                w.select_range(0, "end")
                w.icursor("end")
                return "break"
            return None

        self.root.bind_all("<Control-KeyPress>", on_ctrl, add="+")
        menu = tk.Menu(self.root, tearoff=0, bg=BG_CARD_ALT, fg=TEXT_PRIMARY, activebackground=ACCENT)

        def on_menu(event):
            w = event.widget
            menu.delete(0, "end")
            for label, ev in (("Вставить / Paste", "<<Paste>>"), ("Копировать / Copy", "<<Copy>>"),
                              ("Вырезать / Cut", "<<Cut>>")):
                menu.add_command(label=label, command=lambda e=ev: w.event_generate(e))
            menu.tk_popup(event.x_root, event.y_root)

        self.root.bind_class("Entry", "<Button-3>", on_menu, add="+")

    def _move_imported(self, pid: str, delta: int) -> None:
        """Move an imported pack up/down; the order is the conversion priority and is saved."""
        if self.is_running:
            return
        records = load_imported_packs()
        ids = [r.get("pack_id") for r in records]
        if pid not in ids:
            return
        i = ids.index(pid)
        j = i + delta
        if not 0 <= j < len(records):
            return
        records[i], records[j] = records[j], records[i]
        save_imported_packs(records)
        order = [str(r.get("pack_id")) for r in records]
        rank = {p: n for n, p in enumerate(order)}
        gen = sorted((p for p in PACK_CATALOG if p.generic), key=lambda p: rank.get(p.pack_id, 1 << 30))
        PACK_CATALOG[:] = [p for p in PACK_CATALOG if not p.generic] + gen
        convert_ostim.GENERIC_PACKS.sort(key=lambda lf: rank.get(lf[0], 1 << 30))
        builtin = [l for l in convert_ostim.PACK_ORDER if l not in rank]
        convert_ostim.PACK_ORDER[:] = builtin + [l for l in order if l in convert_ostim.PACK_ORDER]
        y = self.pack_canvas.yview()[0]
        self._build_pack_rows()
        self.root.update_idletasks()
        self.pack_canvas.yview_moveto(y)

    def _remove_imported(self, pid: str) -> None:
        """Remove an imported pack from imported_packs.json, game scenes folder, and cache."""
        if self.is_running:
            return
        pk = PACK_BY_ID.get(pid)
        if not pk or not getattr(pk, "generic", False):
            return
        name = pk.display_ru if self.lang == "ru" else pk.display_en
        if not messagebox.askyesno(
            self.tr("confirm_remove_title"),
            self.tr("confirm_remove_body", name=name, pid=pid),
        ):
            return

        # 1. Remove from imported_packs.json
        records = [r for r in load_imported_packs() if str(r.get("pack_id")) != pid]
        save_imported_packs(records)

        # 2. Remove from in-memory registries
        PACK_BY_ID.pop(pid, None)
        PACK_CATALOG[:] = [p for p in PACK_CATALOG if p.pack_id != pid]
        convert_ostim.GENERIC_PACKS[:] = [lf for lf in convert_ostim.GENERIC_PACKS if lf[0] != pid]
        convert_ostim.PACK_ORDER[:] = [l for l in convert_ostim.PACK_ORDER if l != pid]
        self.imported.discard(pid)
        self.local_archives.pop(pid, None)
        self.pack_vars.pop(pid, None)

        # 3. Remove installed scene folder from mods\OStimGTA\data\scenes\<pid>
        mods_dir = self.mods_dir_var.get().strip()
        if mods_dir:
            scene_dir = os.path.join(mods_dir, "OStimGTA", "data", "scenes", pid)
            if os.path.isdir(scene_dir):
                shutil.rmtree(scene_dir, ignore_errors=True)

        # 4. Remove unpacked cache folder & cached zip if present
        cache_root = get_cache_root()
        if pk.cache_folder and pk.cache_folder != "__base__":
            shutil.rmtree(os.path.join(cache_root, "packs", pk.cache_folder), ignore_errors=True)
        for dl in pk.downloads:
            for ext in (".zip", ".7z"):
                zp = os.path.join(cache_root, "zips", f"{dl.key}{ext}")
                if os.path.isfile(zp):
                    try:
                        os.remove(zp)
                    except OSError:
                        pass

        # 5. Refresh UI
        y = self.pack_canvas.yview()[0]
        self._build_pack_rows()
        self.root.update_idletasks()
        self.pack_canvas.yview_moveto(y)
        self._refresh_pack_statuses()
        self._update_summary()
        self._refresh_cache_button()
        self.status_var.set(self.tr("pack_removed", name=name))

    def _bake_contacts(self, out_dir: str) -> None:
        """data/contact_tracks.bin: where hands, mouth and feet touch in every scene. Without it the game runs
        solo scenes with no hand IK at all (the hand misses the body by ~10 cm)."""
        self._emit("log", "[Contacts] Расчёт касаний рук, рта и ног по всем сценам...")

        def prog(done: int, total: int) -> None:
            self._emit("progress", (99.0, f"Касания: {done:,} / {total:,} сцен"))

        try:
            bake_contacts.bake_dist(out_dir, log=lambda line: self._emit("log", line), progress=prog,
                                    cancel=self.cancel_event)
        except Exception as exc:
            self._emit("log", f"[Contacts] ОШИБКА расчёта касаний: {exc}")
        if self.cancel_event.is_set():
            raise convert_ostim.ConversionCancelled()

    @staticmethod
    def _pack_repos(pk: object) -> List[str]:
        """Every GitHub repository listed for a pack (main repo first)."""
        if isinstance(pk, ReferencePack):
            return list(pk.repos)
        repos: List[str] = []
        for r in [getattr(pk, "repo", "")] + [parse_github_repo(d.url) or "" for d in getattr(pk, "downloads", ())]:
            if r and r.lower() not in {x.lower() for x in repos}:
                repos.append(r)
        return repos

    def _build_pack_row(self, pk: object, idx: int, tier: int) -> None:
        row_bg = BG_INPUT if idx % 2 == 0 else "#151822"
        is_info = isinstance(pk, ReferencePack)
        repos = [] if getattr(pk, "generic", False) else self._pack_repos(pk)
        parent: tk.Widget = self.pack_inner
        if len(repos) > 1:  # pack built from several repositories: one frame around all of them
            parent = tk.Frame(self.pack_inner, bg=row_bg, highlightthickness=1,
                              highlightbackground=self.TIER_COLORS.get(tier, BORDER))
            parent.pack(fill="x", padx=2, pady=2)
        row = tk.Frame(parent, bg=row_bg, padx=8, pady=4)
        row.pack(fill="x")
        pid = pk.pack_id
        repo = pk.repo
        url = f"https://github.com/{repo}" if repo else getattr(pk, "page_url", "")

        if not is_info and self.pack_vars.get(pid) is None:
            self.pack_vars[pid] = tk.BooleanVar(value=pk.required)
        cb = tk.Label(row, text="●", bg=row_bg, fg=self.TIER_COLORS.get(tier, TEXT_SECONDARY),
                      font=("Segoe UI", 8), width=2)
        cb.pack(side="left")
        if getattr(pk, "generic", False):  # imported packs: order = priority, movable
            order = [r.get("pack_id") for r in load_imported_packs()]
            pos = order.index(pid) if pid in order else -1
            for txt, delta, tip in (("▲", -1, "tip_move_up"), ("▼", 1, "tip_move_down")):
                can = 0 <= pos + delta < len(order) and pos >= 0
                mb = tk.Button(row, text=txt, command=lambda d=delta: self._move_imported(pid, d), relief="flat",
                               bd=0, bg=row_bg, fg=TEXT_PRIMARY if can else BORDER, activebackground="#30364D",
                               activeforeground=TEXT_PRIMARY, disabledforeground=BORDER, font=("Segoe UI", 8),
                               width=2, cursor="hand2" if can else "arrow", state="normal" if can else "disabled")
                mb.pack(side="left", padx=(0, 2))
                ToolTip(mb, lambda t=tip: self.tr(t))
            rb = tk.Button(row, text="✕", command=lambda p=pid: self._remove_imported(p), relief="flat",
                           bd=0, bg=row_bg, fg=COLOR_RED, activebackground="#4A1D24",
                           activeforeground=COLOR_RED, font=("Segoe UI", 8, "bold"),
                           width=2, cursor="hand2")
            rb.pack(side="left", padx=(0, 4))
            ToolTip(rb, lambda: self.tr("tip_remove_pack"))

        name_box = tk.Frame(row, bg=row_bg)
        name_box.pack(side="left", fill="x", expand=True)
        name = pk.display_ru if self.lang == "ru" else pk.display_en
        lbl_name = tk.Label(name_box, text=name, bg=row_bg,
                            fg=TEXT_SECONDARY if (is_info and tier == 4) else TEXT_PRIMARY,
                            font=("Segoe UI Semibold" if getattr(pk, "required", False) else "Segoe UI", 9),
                            anchor="w")
        lbl_name.pack(fill="x")
        if is_info:
            note_txt = pk.note_ru if self.lang == "ru" else pk.note_en
        else:
            note = PACK_NOTES.get(pid)
            note_txt = (note[0] if self.lang == "ru" else note[1]) if note else getattr(pk, "note", "")
        if note_txt:
            tk.Label(name_box, text=note_txt, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8), anchor="w",
                     justify="left", wraplength=520).pack(fill="x")

        n_anims = getattr(pk, "anims", 0)
        tk.Label(row, text=f"{n_anims:,}" if n_anims else "—", bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                 width=9, anchor="e").pack(side="left", padx=(4, 0))
        meta = f"{pk.scenes:,}" if pk.scenes else "—"
        lbl_meta = tk.Label(row, text=meta, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 9), width=8, anchor="e")
        lbl_meta.pack(side="left", padx=(4, 8))

        lbl_status = tk.Label(row, text="", bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8, "bold"),
                              width=14, anchor="center")
        # no status column: the list only shows what is there

        btn_zip = None  # local archives go through the importer at the top

        install_link = tier == 1 or (tier == 0 and getattr(pk, "tier", 2) == 1)
        if not url:  # imported from a local archive: nothing to copy, keep the column width
            spacer = self._make_btn(row, "", lambda: None, small=True)
            spacer.configure(width=20, state="disabled", bg=row_bg, relief="flat", cursor="arrow")
            spacer.pack(side="left")
            self.pack_row_widgets[pid] = {"cb": cb, "name": lbl_name, "meta": lbl_meta, "status": lbl_status,
                                          "btn_zip": None, "btn_git": None}
            return
        def git_button(owner: tk.Widget, link: str, open_lic: bool = install_link) -> tk.Button:
            is_nexus = "nexusmods.com" in link.lower()
            if tier == 0:
                lbl = "⎇ git"
            elif is_nexus:
                lbl = self.tr("btn_nexus_install" if open_lic else "btn_nexus_read")
            else:
                lbl = self.tr("btn_git_install" if open_lic else "btn_git_read")
            b = self._make_btn(
                owner, lbl,
                lambda u=link: self._copy_link(u), small=True, fg=COLOR_GREEN if open_lic else COLOR_CYAN,
            )
            b.configure(width=20)
            b.pack(side="left")
            ToolTip(b, lambda n=is_nexus: self.tr("tip_nexus_read" if n else "tip_git_read"))
            return b

        if len(repos) > 1:
            tk.Label(row, text="", bg=row_bg, width=22).pack(side="left")  # git column of the header row
            btn_git = None
            for r in repos:
                sub = tk.Frame(parent, bg=row_bg, padx=8, pady=2)
                sub.pack(fill="x")
                tk.Label(sub, text="", bg=row_bg, width=2).pack(side="left")
                tk.Label(sub, text="↳  " + r, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                         anchor="w").pack(side="left", fill="x", expand=True)
                # the open licence is the main repository's; other parts (patches, sources) are read-only links
                b = git_button(sub, f"https://github.com/{r}", install_link and r.lower() == repo.lower())
                btn_git = btn_git or b
            tk.Frame(parent, bg=row_bg, height=3).pack(fill="x")
        else:
            btn_git = git_button(row, url)

        if not is_info:
            self.pack_row_widgets[pid] = {"cb": cb, "name": lbl_name, "meta": lbl_meta, "status": lbl_status,
                                          "btn_zip": btn_zip, "btn_git": btn_git}

    # -----------------------------------------------------------------------
    # Universal importer
    # -----------------------------------------------------------------------

    def _import_set_busy(self, busy: bool) -> None:
        self.import_busy = busy
        st = "disabled" if busy else "normal"
        self.btn_imp_do.configure(state=st)
        self.btn_imp_arch.configure(state=st)

    def _importer_link(self) -> None:
        if self.is_running or self.import_busy:
            return
        repo = parse_github_repo(self.import_var.get())
        if not repo:
            messagebox.showerror(APP_TITLE, self.tr("imp_bad_url"))
            return
        if repo.lower() == "versuchdrei/ostimng":
            self.import_var.set("")
            messagebox.showinfo(APP_TITLE, self.tr("imp_base_already"))
            return
        self._import_set_busy(True)
        self.cancel_event.clear()
        threading.Thread(target=self._bg_import_repo, args=(repo,), daemon=True).start()

    def _importer_archive(self) -> None:
        if self.is_running or self.import_busy:
            return
        chosen = filedialog.askopenfilename(
            title=self.tr("imp_archive"),
            filetypes=[("Archives (*.zip, *.7z)", "*.zip *.7z"), ("All files", "*.*")],
        )
        if not chosen:
            return
        self._import_set_busy(True)
        self.cancel_event.clear()
        threading.Thread(target=self._bg_import_archive, args=(os.path.abspath(chosen),), daemon=True).start()

    @staticmethod
    def _short_name(name: str) -> str:
        short = re.sub(r"(?i)[-_]*(port[-_]*to|for)[-_]*ostim([-_]*(sa|se|standalone|ng))?$", "", name)
        return re.sub(r"[^A-Za-z0-9_-]+", "_", short or name).strip("_-") or "Pack"

    def _new_record(self, key_field: str, key_value: str, stem: str, folder: str) -> Dict[str, object]:
        for r in load_imported_packs():  # same source imported before: keep its id and folder
            if r.get(key_field) == key_value:
                return dict(r)
        pack_id, n = stem, 2
        taken = set(PACK_BY_ID) | set(convert_ostim.PACK_ORDER)
        while pack_id in taken:
            pack_id, n = f"{stem}{n}", n + 1
        return {"pack_id": pack_id, "folder": folder, "key": folder, "repo": "", "url": "", "tier": 0}

    def _bg_import_repo(self, repo: str) -> None:
        try:
            meta: Dict[str, object] = {}
            try:
                meta = json.loads(_http_get_bytes(f"https://api.github.com/repos/{repo}", 8.0))
            except Exception as exc:
                code = getattr(exc, "code", None) or getattr(getattr(exc, "response", None), "status_code", None)
                if code == 404:
                    self._emit("import_done", {"error": self.tr("imp_not_found", repo=repo)})
                    return
                # 403/429 = the anonymous API limit (60 requests an hour) is used up; offline -> try plain GitHub
            if meta:
                repo = str(meta.get("full_name") or repo)
                dl_url = f"https://github.com/{repo}/archive/refs/heads/{meta.get('default_branch') or 'main'}.zip"
                try:
                    rel = json.loads(_http_get_bytes(f"https://api.github.com/repos/{repo}/releases/latest", 8.0))
                    assets = [a for a in rel.get("assets", []) if str(a.get("name", "")).lower().endswith(".zip")]
                    if assets:
                        dl_url = str(max(assets, key=lambda a: int(a.get("size", 0)))["browser_download_url"])
                except Exception:
                    pass
            else:
                dl_url = self._release_zip_without_api(repo) or f"https://github.com/{repo}/archive/HEAD.zip"
            folder = "gen_" + re.sub(r"[^a-z0-9_-]+", "_", repo.lower())
            rec = self._new_record("repo", repo, self._short_name(repo.split("/")[1]), folder)
            rec.update(repo=repo, url=dl_url, title=str(meta.get("name") or repo.split("/")[1]),
                       description=str(meta.get("description") or ""))
            dest = os.path.join(self.cache_root, "packs", str(rec["folder"]))
            zips_dir = os.path.join(self.cache_root, "zips")
            os.makedirs(zips_dir, exist_ok=True)
            self._ensure_download_and_extract(DownloadItem(key=str(rec["key"]), url=dl_url), dest, repo, zips_dir,
                                              0.0, 100.0)
            self._bg_finish_import(rec, dest, repo)
        except convert_ostim.ConversionCancelled:
            self._emit("import_done", {"error": self.tr("status_cancelled")})
        except Exception as exc:
            self._emit("import_done", {"error": f"{repo}: {exc}"})

    @staticmethod
    def _release_zip_without_api(repo: str) -> str:
        """Largest .zip of the latest release, read from github.com pages (no API quota)."""
        try:
            req = urllib.request.Request(f"https://github.com/{repo}/releases/latest", method="HEAD",
                                         headers={"User-Agent": "OStimGTA-Installer"})
            with urllib.request.urlopen(req, timeout=10) as resp:
                tag = resp.geturl().rstrip("/").split("/releases/tag/")[-1] if "/releases/tag/" in resp.geturl() else ""
            if not tag:
                return ""
            page = _http_get_bytes(f"https://github.com/{repo}/releases/expanded_assets/{tag}", 10.0).decode("utf-8", "replace")
            links = re.findall(r'href="(/[^"]+/releases/download/[^"]+\.zip)"', page)
            return f"https://github.com{links[0]}" if links else ""
        except Exception:
            return ""

    def _bg_import_archive(self, archive: str) -> None:
        name = os.path.basename(archive)
        try:
            stem = self._short_name(os.path.splitext(name)[0])
            rec = self._new_record("archive", archive, stem, "gen_local_" + stem.lower())
            rec.update(archive=archive, title=os.path.splitext(name)[0])
            dest = os.path.join(self.cache_root, "packs", str(rec["folder"]))
            if os.path.isdir(dest):
                shutil.rmtree(dest, ignore_errors=True)
            zips_dir = os.path.join(self.cache_root, "zips")
            os.makedirs(zips_dir, exist_ok=True)
            self._ensure_download_and_extract(DownloadItem(key=str(rec["key"]), url=""), dest, name, zips_dir,
                                              0.0, 100.0, override_archive=archive)
            self._bg_finish_import(rec, dest, name)
        except convert_ostim.ConversionCancelled:
            self._emit("import_done", {"error": self.tr("status_cancelled")})
        except Exception as exc:
            self._emit("import_done", {"error": f"{name}: {exc}"})

    def _bg_finish_import(self, rec: Dict[str, object], dest: str, name: str) -> None:
        hkx, scenes = convert_ostim.count_generic_pack(dest)
        if hkx == 0 and scenes == 0:   # scenes-only or animations-only repos are parts of a bigger pack
            self._emit("import_done", {"error": self.tr("imp_not_ostim", repo=name, hkx=hkx, scenes=scenes)})
            return
        rec.update(hkx=hkx, scenes=scenes, mb=max(1, compute_dir_size(dest) // (1024 * 1024)))
        self._emit("import_done", {"rec": rec})

    def _on_import_done(self, payload: Dict[str, object]) -> None:
        self._import_set_busy(False)
        self.progress_var.set(0.0)
        if "error" in payload:
            self.status_var.set(str(payload["error"]))
            messagebox.showerror(APP_TITLE, str(payload["error"]))
            return
        rec = dict(payload["rec"])  # type: ignore
        key = "archive" if rec.get("archive") else "repo"
        records = [r for r in load_imported_packs() if r.get(key) != rec[key]]
        records.append(rec)
        save_imported_packs(records)
        pk = register_generic(rec)
        PACK_CATALOG[:] = [p if p.pack_id != pk.pack_id else pk for p in PACK_CATALOG]
        PACK_BY_ID[pk.pack_id] = pk
        self.imported.add(pk.pack_id)
        if rec.get("archive"):
            self.local_archives[pk.pack_id] = str(rec["archive"])
        self._build_pack_rows()
        self.pack_vars[pk.pack_id].set(True)
        self.import_var.set("")
        self._refresh_pack_statuses()
        self._update_summary()
        self._start_install()

    # -----------------------------------------------------------------------
    # UI State & Localization
    # -----------------------------------------------------------------------

    def _toggle_lang(self) -> None:
        self.lang = "en" if self.lang == "ru" else "ru"
        self._refresh_texts()
        self._refresh_env_indicators()
        self._refresh_pack_statuses()
        self._refresh_cache_button()

    def _refresh_texts(self) -> None:
        self.lbl_subtitle.configure(text=self.tr("subtitle"))
        self.btn_lang.configure(text=self.tr("lang_btn"))
        self.lbl_sec1.configure(text=self.tr("sec_mods"))
        self.btn_browse.configure(text=self.tr("browse"))
        self.btn_open_mods.configure(text=self.tr("open_folder"))
        self.lbl_vh_link.configure(text=self.tr("vh_download"))
        self.chk_asi.configure(text=self.tr("asi_install_cb"))
        self.lbl_sec2.configure(text=self.tr("sec_packs"))
        self.btn_preset_base.configure(text=self.tr("preset_base"))
        self.btn_preset_rec.configure(text=self.tr("preset_rec"))
        self.btn_preset_all.configure(text=self.tr("preset_all"))
        self.btn_install.configure(text=self.tr("btn_install"))
        self.chk_reconvert.configure(text=self.tr("reconvert_cb"))
        self.btn_cancel.configure(text=self.tr("btn_cancel"))
        self.btn_toggle_log.configure(text=self.tr("log_hide") if self.log_visible else self.tr("log_show"))

        self.lbl_imp.configure(text=self.tr("imp_label"))
        self.lbl_col_pack.configure(text=self.tr("col_pack"))
        self.lbl_col_scenes.configure(text=self.tr("col_scenes"))
        self.lbl_col_anims.configure(text=self.tr("col_anims"))
        self.btn_imp_do.configure(text=self.tr("imp_do"))
        self.btn_imp_arch.configure(text=self.tr("imp_archive"))
        self._build_pack_rows()
        self._refresh_pack_statuses()

        if not self.is_running and not self.status_var.get():
            self.status_var.set(self.tr("status_ready"))
        self._update_summary()

    def _bg_check_github_release(self) -> None:
        info = fetch_ostimgta_release(timeout=4.0)
        self._emit("gh_release", info)

    def _sync_packs_from_mods_dir(self, fallback_preset: Optional[str] = None) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        installed = get_installed_packs(mods_dir)
        self.imported |= installed
        if installed:
            selected = installed | {"OStim"}
            if self.pack_row_widgets:
                self._build_pack_rows()
            for pk in PACK_CATALOG:
                self.pack_vars[pk.pack_id].set(pk.required or pk.pack_id in selected)
            self._update_summary()
        elif fallback_preset:
            self._apply_preset(fallback_preset)

    def _on_mods_dir_changed(self) -> None:
        self._sync_packs_from_mods_dir()
        self._refresh_env_indicators()
        self._refresh_pack_statuses()

    def _refresh_env_indicators(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        parent_dir = os.path.dirname(mods_dir) if mods_dir else ""
        vise_exists = bool(parent_dir) and (
            os.path.isfile(os.path.join(parent_dir, "vise_core.dll"))
            or os.path.isfile(os.path.join(mods_dir, "vise_core.dll"))
        )
        vh_exists = bool(mods_dir) and (
            os.path.isfile(os.path.join(mods_dir, "ViceHook.dll"))
            or os.path.isfile(os.path.join(parent_dir, "ViceHook.dll"))
            or os.path.isfile(os.path.join(parent_dir, "compat", "ViceHook.dll"))
        )
        if vh_exists:
            self.lbl_vh_dot.configure(fg=COLOR_GREEN)
            self.lbl_vh_text.configure(
                text=self.tr("vise_found" if vise_exists else "vh_found"),
                fg=COLOR_GREEN,
            )
            self.lbl_vh_link.pack_forget()
        else:
            self.lbl_vh_dot.configure(fg=COLOR_AMBER)
            self.lbl_vh_text.configure(text=self.tr("vh_missing"), fg=COLOR_AMBER)
            if not self.lbl_vh_link.winfo_ismapped():
                self.lbl_vh_link.pack(side="left", padx=(0, 18))

        dst_asi = os.path.join(mods_dir, ASI_NAME) if mods_dir else ""
        asi_in_mods = bool(dst_asi) and os.path.isfile(dst_asi)
        self.bundled_asi = find_bundled_asi()

        if not self.gh_check_done:
            self.lbl_asi_status.configure(text=self.tr("asi_checking"), fg=TEXT_SECONDARY)
        elif self.gh_release and self.gh_release.get("asi_url"):
            ver = str(self.gh_release.get("version") or self.gh_release.get("tag") or "?")
            gh_sha = str(self.gh_release.get("asi_sha256") or "").lower()
            is_current = False
            if asi_in_mods and gh_sha:
                try:
                    is_current = compute_file_sha256(dst_asi) == gh_sha
                except OSError:
                    is_current = False
            if is_current:
                self.lbl_asi_status.configure(text=self.tr("asi_gh_current", ver=ver), fg=COLOR_GREEN)
            else:
                self.lbl_asi_status.configure(text=self.tr("asi_gh_available", ver=ver), fg=COLOR_CYAN)
        elif self.bundled_asi:
            self.lbl_asi_status.configure(text=self.tr("asi_local_only"), fg=COLOR_AMBER)
        elif asi_in_mods:
            self.lbl_asi_status.configure(text=self.tr("asi_found_in_mods"), fg=COLOR_GREEN)
        else:
            self.lbl_asi_status.configure(text=self.tr("asi_unavailable"), fg=COLOR_AMBER)

    def _refresh_pack_statuses(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        for pk in PACK_CATALOG:
            w = self.pack_row_widgets.get(pk.pack_id)
            if not w:
                continue
            installed = bool(mods_dir) and is_pack_installed(mods_dir, pk.pack_id)
            w["status"].configure(text=self.tr("status_installed") if installed else "", fg=COLOR_GREEN)

    def _refresh_cache_button(self) -> None:
        sz = compute_dir_size(self.cache_root)
        self.btn_clear_cache.configure(text=self.tr("btn_clear_cache", size=format_size(sz)))

    def _apply_preset(self, preset: str) -> None:
        if self.is_running:
            return
        if preset == "base":
            selected = {"OStim"}
        elif preset == "recommended":
            selected = {"OStim"}
        else:
            selected = {p.pack_id for p in PACK_CATALOG if not p.manual_only}
        for pk in PACK_CATALOG:
            self.pack_vars[pk.pack_id].set(pk.required or pk.pack_id in selected)
        self._update_summary()

    def _update_summary(self) -> None:
        sel = [p for p in PACK_CATALOG if self.pack_vars[p.pack_id].get() and (p.required or p.pack_id in self.imported)]
        total_scenes = sum(p.scenes for p in sel)
        total_mb = sum(0 if p.pack_id in self.local_archives else p.approx_mb for p in sel)

        self.lbl_summary.configure(
            text=self.tr("summary_fmt", n=len(sel), scenes=total_scenes, mb=total_mb)
        )

    def _browse_mods_dir(self) -> None:
        cur = self.mods_dir_var.get().strip()
        initial = cur if os.path.isdir(cur) else os.path.expanduser("~")
        chosen = filedialog.askdirectory(title=self.tr("select_mods_title"), initialdir=initial)
        if chosen:
            self.mods_dir_var.set(os.path.normpath(chosen))

    def _open_mods_dir(self) -> None:
        p = self.mods_dir_var.get().strip()
        if not p:
            return
        if not os.path.isdir(p):
            try:
                os.makedirs(p, exist_ok=True)
            except OSError as exc:
                messagebox.showerror(APP_TITLE, str(exc))
                return
        if sys.platform == "win32":
            os.startfile(p)
        else:
            webbrowser.open(f"file://{p}")

    def _pick_local_archive(self, pack_id: str) -> None:
        if self.is_running:
            return
        chosen = filedialog.askopenfilename(
            title=self.tr("select_archive_title", pack=pack_id),
            filetypes=[("Archives (*.zip, *.7z)", "*.zip *.7z"), ("All files", "*.*")],
        )
        if chosen:
            self.local_archives[pack_id] = os.path.abspath(chosen)
            self.pack_vars[pack_id].set(True)
            self._refresh_pack_statuses()
            self._update_summary()
            self._append_log(f"[Local Archive] {pack_id} -> {chosen}")

    def _toggle_log(self) -> None:
        self.log_visible = not self.log_visible
        if self.log_visible:
            self.log_frame.pack(fill="both", expand=True, pady=(8, 0))
        else:
            self.log_frame.pack_forget()
        self.btn_toggle_log.configure(text=self.tr("log_hide") if self.log_visible else self.tr("log_show"))

    def _clear_cache(self) -> None:
        if self.is_running:
            return
        if not os.path.isdir(self.cache_root):
            self._refresh_cache_button()
            return
        if not messagebox.askyesno(
            self.tr("confirm_clear_title"),
            self.tr("confirm_clear_body", path=display_path(self.cache_root)),
        ):
            return
        try:
            shutil.rmtree(self.cache_root)
            self._append_log(self.tr("cache_cleared"))
            self.status_var.set(self.tr("cache_cleared"))
        except Exception as exc:
            messagebox.showerror(APP_TITLE, str(exc))
        self._refresh_cache_button()

    def _append_log(self, line: str) -> None:
        self.txt_log.configure(state="normal")
        self.txt_log.insert("end", line + "\n")
        self.txt_log.see("end")
        self.txt_log.configure(state="disabled")

    def _set_controls_busy(self, busy: bool) -> None:
        self.is_running = busy
        state = "disabled" if busy else "normal"
        self.btn_install.configure(state=state, bg=ACCENT_DISABLED if busy else ACCENT)
        self.btn_cancel.configure(state="normal" if busy else "disabled")
        self.chk_reconvert.configure(state=state)
        self.btn_browse.configure(state=state)
        self.btn_clear_cache.configure(state=state)
        self.btn_preset_base.configure(state=state)
        self.btn_preset_rec.configure(state=state)
        self.btn_preset_all.configure(state=state)
        self.ent_mods.configure(state=state)
        self.chk_asi.configure(state=state)
        self.btn_imp_do.configure(state=state)
        self.btn_imp_arch.configure(state=state)
        self.ent_import.configure(state=state)
        for pk in PACK_CATALOG:
            w = self.pack_row_widgets.get(pk.pack_id)
            if not w:
                continue
            if w.get("btn_git") is not None:
                w["btn_git"].configure(state="normal")

    # -----------------------------------------------------------------------
    # Installation Worker Pipeline
    # -----------------------------------------------------------------------

    def _start_install(self) -> None:
        if self.is_running:
            return
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            messagebox.showwarning(APP_TITLE, self.tr("err_no_mods_dir"))
            return

        selected_ids = [p.pack_id for p in PACK_CATALOG
                        if self.pack_vars[p.pack_id].get() and (p.required or p.pack_id in self.imported)]
        if "OStim" not in selected_ids:
            selected_ids.insert(0, "OStim")

        # If legacy packs from a previous version exist in mods/OStimGTA/data/scenes/, warn before
        # running a full conversion that would rebuild data/scenes/ from scratch.
        reconvert = bool(self.reconvert_var.get())
        installed_known = get_installed_packs(mods_dir)
        legacy_packs = stale_packs_present(mods_dir)
        will_skip_packs = (
            not reconvert
            and not self.local_archives
            and len(installed_known) > 0
            and set(selected_ids).issubset(installed_known)
        )
        if legacy_packs and not will_skip_packs:
            if not messagebox.askyesno(
                self.tr("confirm_legacy_title"),
                self.tr("confirm_legacy_body", packs=", ".join(sorted(legacy_packs))),
            ):
                return

        self.cancel_event.clear()
        self._set_controls_busy(True)
        self.progress_var.set(0.0)
        if not self.log_visible:
            self._toggle_log()

        worker = threading.Thread(
            target=self._install_worker,
            args=(
                mods_dir,
                selected_ids,
                dict(self.local_archives),
                bool(self.install_asi_var.get()),
                bool(self.reconvert_var.get()),
            ),
            daemon=True,
        )
        worker.start()

    def _cancel_install(self) -> None:
        if not self.is_running:
            return
        self.cancel_event.set()
        self.status_var.set(self.tr("status_cancelling"))
        self.btn_cancel.configure(state="disabled")

    def _emit(self, kind: str, payload: object) -> None:
        self.ui_queue.put((kind, payload))

    def _ensure_download_and_extract(
        self,
        item: DownloadItem,
        dest_dir: str,
        display_name: str,
        zips_dir: str,
        p_start: float,
        p_end: float,
        override_archive: Optional[str] = None,
    ) -> None:
        marker_path = os.path.join(dest_dir, f".ready_{item.key}.json")
        if override_archive is None and os.path.isfile(marker_path):
            self._emit("log", f"[Cache] {display_name} ({item.key}) already unpacked — skipping download.")
            self._emit("progress", (p_end, f"Cached: {display_name}"))
            return

        if override_archive is not None:
            archive_path = override_archive
            self._emit("log", f"[Local] Using archive: {archive_path}")
        else:
            archive_path = os.path.join(zips_dir, f"{item.key}.zip")
            if not os.path.isfile(archive_path):
                url = resolve_github_release_url(item, lambda m: self._emit("log", m))
                self._emit("log", f"[Download] {display_name} <- {url}")
                p_mid = p_start + (p_end - p_start) * 0.75

                def on_dl(done_b: int, tot_b: Optional[int], speed: float) -> None:
                    done_mb = done_b / (1024 * 1024)
                    if tot_b and tot_b > 0:
                        frac = min(1.0, done_b / tot_b)
                        tot_str = f"{tot_b / (1024 * 1024):.1f} MB"
                        msg = self.tr("dl_status", name=display_name, done=done_mb, tot=tot_str, speed=speed)
                    else:
                        frac = 0.5
                        msg = self.tr("dl_status_unk", name=display_name, done=done_mb, speed=speed)
                    self._emit("progress", (p_start + frac * (p_mid - p_start), msg))

                download_file_stream(url, archive_path, on_dl, self.cancel_event)
            else:
                self._emit("log", f"[Cache] ZIP found: {os.path.basename(archive_path)}")

        # Extract archive
        extract_target = os.path.join(dest_dir, item.extract_subdir) if item.extract_subdir else dest_dir
        self._emit("log", f"[Extract] {os.path.basename(archive_path)} -> {display_path(extract_target)}")
        p_ext_start = p_start + (p_end - p_start) * 0.75

        def on_ext(cur: int, tot: int) -> None:
            frac = min(1.0, cur / max(1, tot))
            msg = self.tr("extract_status", name=display_name, cur=cur, tot=tot)
            self._emit("progress", (p_ext_start + frac * (p_end - p_ext_start), msg))

        extract_archive(archive_path, extract_target, on_ext, self.cancel_event)

        if override_archive is None:
            with open(marker_path, "w", encoding="utf-8") as mf:
                json.dump({"key": item.key, "ts": time.time()}, mf)
        self._emit("progress", (p_end, f"Ready: {display_name}"))

    def _install_or_update_asi(self, mods_dir: str) -> bool:
        """Install or update OStimGTA.asi from GitHub Releases (with local fallback & SHA-256 check).

        Returns True if OStimGTA.asi was written/updated, False if already up to date or skipped.
        """
        dst_asi = os.path.join(mods_dir, ASI_NAME)
        existing_hash = compute_file_sha256(dst_asi) if os.path.isfile(dst_asi) else None
        local_asi = find_bundled_asi()
        local_hash = compute_file_sha256(local_asi) if (local_asi and os.path.isfile(local_asi)) else None

        rel = fetch_ostimgta_release(timeout=4.0)
        if rel is not None:
            self._emit("gh_release", rel)
        elif self.gh_release is not None:
            rel = self.gh_release

        if rel and rel.get("asi_url"):
            gh_url = str(rel["asi_url"])
            gh_sha = str(rel.get("asi_sha256") or "").lower() or None
            gh_ver = str(rel.get("version") or rel.get("tag") or "latest")

            if existing_hash and gh_sha and existing_hash == gh_sha:
                self._emit("log", f"[ASI] OStimGTA.asi уже актуален (v{gh_ver}, SHA-256: {existing_hash[:16]}...)")
                return False

            if local_asi and local_hash and gh_sha and local_hash == gh_sha:
                tmp_dst = dst_asi + ".tmp"
                shutil.copy2(local_asi, tmp_dst)
                copied_hash = compute_file_sha256(tmp_dst)
                if copied_hash != gh_sha:
                    try:
                        os.remove(tmp_dst)
                    except OSError:
                        pass
                    raise RuntimeError(self.tr("asi_hash_mismatch"))
                os.replace(tmp_dst, dst_asi)
                self._emit("log", f"[ASI] Установлен OStimGTA.asi v{gh_ver} (локальный, SHA-256 проверен: {copied_hash})")
                return True

            self._emit("log", f"[ASI] Скачивание OStimGTA.asi v{gh_ver} <- {gh_url}")
            tmp_dst = dst_asi + ".tmp"

            def on_asi_dl(done_b: int, tot_b: Optional[int], speed: float) -> None:
                done_mb = done_b / (1024 * 1024)
                if tot_b and tot_b > 0:
                    tot_str = f"{tot_b / (1024 * 1024):.1f} MB"
                    msg = self.tr("dl_status", name=ASI_NAME, done=done_mb, tot=tot_str, speed=speed)
                else:
                    msg = self.tr("dl_status_unk", name=ASI_NAME, done=done_mb, speed=speed)
                self._emit("progress", (3.0, msg))

            try:
                download_file_stream(gh_url, tmp_dst, on_asi_dl, self.cancel_event)
                dl_hash = compute_file_sha256(tmp_dst)
                if gh_sha and dl_hash != gh_sha:
                    raise RuntimeError(self.tr("asi_hash_mismatch"))
                if existing_hash and dl_hash == existing_hash:
                    try:
                        os.remove(tmp_dst)
                    except OSError:
                        pass
                    self._emit("log", f"[ASI] OStimGTA.asi уже актуален (v{gh_ver}, SHA-256: {dl_hash[:16]}...)")
                    return False
                os.replace(tmp_dst, dst_asi)
                self._emit(
                    "log",
                    f"[ASI] Обновлён OStimGTA.asi v{gh_ver} (GitHub) -> {dst_asi} "
                    f"({os.path.getsize(dst_asi):,} bytes, SHA-256: {dl_hash})",
                )
                return True
            except Exception:
                if os.path.exists(tmp_dst):
                    try:
                        os.remove(tmp_dst)
                    except OSError:
                        pass
                raise

        # GitHub unreachable or no .asi asset in latest release -> fallback to local OStimGTA.asi
        if local_asi and local_hash:
            if existing_hash == local_hash:
                self._emit("log", f"[ASI] OStimGTA.asi уже актуален (SHA-256: {existing_hash[:16]}...)")
                return False
            tmp_dst = dst_asi + ".tmp"
            shutil.copy2(local_asi, tmp_dst)
            copied_hash = compute_file_sha256(tmp_dst)
            if copied_hash != local_hash:
                try:
                    os.remove(tmp_dst)
                except OSError:
                    pass
                raise RuntimeError(self.tr("asi_hash_mismatch"))
            os.replace(tmp_dst, dst_asi)
            self._emit(
                "log",
                f"[ASI] Установлен локальный OStimGTA.asi -> {dst_asi} "
                f"({os.path.getsize(dst_asi):,} bytes, SHA-256: {copied_hash})",
            )
            return True

        if existing_hash:
            self._emit("log", "[ASI] GitHub недоступен; оставлен существующий OStimGTA.asi в папке модов.")
        else:
            self._emit("log", "[ASI] Предупреждение: GitHub недоступен и локальный OStimGTA.asi не найден.")
        return False

    def _install_worker(
        self,
        mods_dir: str,
        selected_ids: List[str],
        local_archives: Dict[str, str],
        install_asi: bool,
        reconvert: bool,
    ) -> None:
        try:
            os.makedirs(mods_dir, exist_ok=True)
            out_dir = os.path.join(mods_dir, "OStimGTA")

            # 1. Install / update OStimGTA.asi from GitHub Releases (or local fallback)
            asi_updated = False
            if install_asi:
                asi_updated = self._install_or_update_asi(mods_dir)

            # 2. Smart pack skip: preserve existing installed packs when updating ASI (including
            #    legacy v1.5.x installs!), and auto-bake contact_tracks.bin if missing.
            installed_packs = get_installed_packs(mods_dir)
            selected_set = {pid for pid in selected_ids if pid in PACK_BY_ID}
            legacy_packs = stale_packs_present(mods_dir)
            if (
                not reconvert
                and not local_archives
                and len(installed_packs) > 0
                and selected_set.issubset(installed_packs)
            ):
                all_kept = sorted(installed_packs | legacy_packs)
                self._emit(
                    "log",
                    f"[Packs] Существующие паки сохранены ({', '.join(all_kept)}) — пересборка не требуется.",
                )
                if not os.path.isfile(os.path.join(out_dir, "data", "contact_tracks.bin")):
                    self._bake_contacts(out_dir)  # installs made before v2.0.0 baked contact tracks
                self._emit("done_asi_only", (asi_updated, out_dir))
                return

            if legacy_packs:
                self._emit(
                    "log",
                    f"[Packs] Пересборка заменит паки предыдущей установки: {', '.join(sorted(legacy_packs))}",
                )

            zips_dir = os.path.join(self.cache_root, "zips")
            base_cache = os.path.join(self.cache_root, "OStimNG")
            packs_cache = os.path.join(self.cache_root, "packs")
            os.makedirs(zips_dir, exist_ok=True)
            os.makedirs(packs_cache, exist_ok=True)

            # Build download/extract queue (5% -> 45% of progress bar)
            jobs: List[Tuple[DownloadItem, str, str, Optional[str]]] = []
            for pid in selected_ids:
                pk = PACK_BY_ID[pid]
                dest = base_cache if pk.cache_folder == "__base__" else os.path.join(packs_cache, pk.cache_folder)
                if pid in local_archives:
                    jobs.append((pk.downloads[0], dest, pk.pack_id, local_archives[pid]))
                else:
                    for dl_item in pk.downloads:
                        jobs.append((dl_item, dest, pk.pack_id, None))

            total_jobs = max(1, len(jobs))
            for idx, (dl_item, dest_dir, label, local_arc) in enumerate(jobs):
                if self.cancel_event.is_set():
                    raise convert_ostim.ConversionCancelled("Cancelled")
                p0 = 5.0 + (idx / total_jobs) * 40.0
                p1 = 5.0 + ((idx + 1) / total_jobs) * 40.0
                self._ensure_download_and_extract(dl_item, dest_dir, label, zips_dir, p0, p1, local_arc)

            ref_data = find_ostimng_data_dir(base_cache)
            if not ref_data:
                raise RuntimeError(f"Could not locate OStimNG data/ folder under {base_cache}")

            # Run conversion (45% -> 100% of progress bar)
            stage_ranges = {
                "bind_pose": (45.0, 47.0),
                "discover": (47.0, 50.0),
                "convert": (50.0, 84.0),
                "verify": (84.0, 90.0),
                "scenes": (90.0, 94.0),
                "icons": (94.0, 97.0),
                "assets": (97.0, 99.0),
                "crosscheck": (99.0, 100.0),
                "done": (100.0, 100.0),
            }

            def on_conv_progress(stage: str, cur: int, tot: int, msg: str) -> None:
                s0, s1 = stage_ranges.get(stage, (50.0, 95.0))
                frac = min(1.0, cur / max(1, tot))
                pct = s0 + frac * (s1 - s0)
                self._emit("progress", (pct, self.tr("convert_status", msg=msg)))

            result = convert_ostim.run_conversion(
                ref_data=ref_data,
                packs_dir=packs_cache,
                out_dir=out_dir,
                enabled_packs=selected_set,
                progress_cb=on_conv_progress,
                log_cb=lambda line: self._emit("log", line),
                force=reconvert,
                cancel_event=self.cancel_event,
            )
            self._bake_contacts(out_dir)
            self._emit("done", (out_dir, result))

        except convert_ostim.ConversionCancelled:
            self._emit("cancelled", None)
        except Exception as exc:
            self._emit("error", str(exc))

    def _poll_ui_queue(self) -> None:
        try:
            while True:
                kind, payload = self.ui_queue.get_nowait()
                if kind == "log":
                    self._append_log(str(payload))
                elif kind == "import_done":
                    self._on_import_done(payload)  # type: ignore
                elif kind == "gh_release":
                    self.gh_release = payload  # type: ignore
                    self.gh_check_done = True
                    self._refresh_env_indicators()
                elif kind == "progress":
                    pct, msg = payload  # type: ignore
                    self.progress_var.set(float(pct))
                    self.status_var.set(str(msg))
                elif kind == "done_asi_only":
                    asi_updated, _out_dir = payload  # type: ignore
                    self.progress_var.set(100.0)
                    msg = self.tr("status_asi_only_done" if asi_updated else "status_asi_only_current")
                    self.status_var.set(msg)
                    self._append_log(f"[Done] {msg}")
                    self._set_controls_busy(False)
                    self._refresh_env_indicators()
                    self._refresh_pack_statuses()
                    self._refresh_cache_button()
                elif kind == "done":
                    out_dir, result = payload  # type: ignore
                    self.progress_var.set(100.0)
                    scenes = int(result.get("total_playable", 0))
                    sec = float(result.get("elapsed", 0.0))
                    self.status_var.set(self.tr("status_done", scenes=scenes, sec=sec))
                    self._set_controls_busy(False)
                    self._refresh_env_indicators()
                    self._refresh_pack_statuses()
                    self._refresh_cache_button()
                    messagebox.showinfo(
                        self.tr("done_dialog_title"),
                        self.tr("done_dialog_body", out=out_dir, scenes=scenes, sec=sec),
                    )
                elif kind == "cancelled":
                    self.status_var.set(self.tr("status_cancelled"))
                    self._append_log("--- CANCELLED ---")
                    self._set_controls_busy(False)
                    self._refresh_cache_button()
                elif kind == "error":
                    err_s = str(payload)
                    self.status_var.set(self.tr("status_error", err=err_s))
                    self._append_log(f"[ERROR] {err_s}")
                    self._set_controls_busy(False)
                    self._refresh_cache_button()
                    messagebox.showerror(APP_TITLE, err_s)
        except queue.Empty:
            pass
        self.root.after(80, self._poll_ui_queue)

    def _on_close(self) -> None:
        if self.is_running:
            self.cancel_event.set()
        self.root.destroy()


def _run_self_test_convert(ref_data: str, out_dir: str) -> int:
    """Hidden CLI self-test: run base OStim conversion (verifies frozen ProcessPoolExecutor)."""
    def safe_log(line: str) -> None:
        if sys.stdout is not None:
            try:
                sys.stdout.write(str(line) + "\n")
                sys.stdout.flush()
            except Exception:
                pass

    try:
        res = convert_ostim.run_conversion(
            ref_data=ref_data,
            packs_dir=None,
            out_dir=out_dir,
            enabled_packs={"OStim"},
            log_cb=safe_log,
        )
        safe_log(f"[SELF-TEST OK] scenes={res.get('total_playable', 0)} elapsed={res.get('elapsed', 0.0):.2f}s")
        return 0
    except Exception as exc:
        if sys.stderr is not None:
            try:
                sys.stderr.write(f"[SELF-TEST FAIL] {exc}\n")
                sys.stderr.flush()
            except Exception:
                pass
        return 1


def main() -> None:
    if len(sys.argv) >= 4 and sys.argv[1] == "--self-test-convert":
        sys.exit(_run_self_test_convert(sys.argv[2], sys.argv[3]))

    enable_windows_dpi_awareness()
    root = tk.Tk()
    OStimLauncherApp(root)
    root.mainloop()


if __name__ == "__main__":
    multiprocessing.freeze_support()
    main()
