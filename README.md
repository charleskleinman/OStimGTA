<div align="center">

# OStimGTA

**OStim Standalone animation & scene framework for Grand Theft Auto VI (`1.0.2.1`)**

🇬🇧 **English** · [🇷🇺 Русский](README.ru.md)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![Latest Release](https://img.shields.io/github/v/release/charleskleinman/OStimGTA?label=Release)](https://github.com/charleskleinman/OStimGTA/releases/latest)
[![Platform](https://img.shields.io/badge/GTA%20VI-1.0.2.1%20%7C%20ViceHook%20%7C%20VISE%20%7C%20PengVIn-informational)](#requirements)

</div>

---

**OStimGTA** is a native plugin for **Grand Theft Auto VI (Xbox Series build `1.0.2.1` under VODKA / Larp / VIctory / Darner, plus Linux PengVIn)** that brings the **OStim Standalone** animation framework into GTA VI — complete with real-time character animations, natural body contact, soft-tissue & procedural physics, physiology effects, PhotoMode & Studio Lighting, Living World systems, expressive faces, 3D audio, staged undressing & anatomy customization, saved actors, Cinematic Director / POV / FreeCam, and a full 12-language in-game UI.

> [!IMPORTANT]
> **18+ Adult-Only Modification.** Minors, animals, and dead NPCs are automatically excluded from all scenes.  
> **Clean Distribution:** No animation packs are bundled in the archive. The included `OStimGTA_Installer.exe` sets up the open-license OStimNG base automatically and lets you import any OStim Standalone animation pack from a GitHub link or a local `.zip` / `.7z` archive.

---

## Features

- **1P, 2P & 3P+ Scenes with Universal Pack Importer:** Supports the base OStimNG scene library plus any OStim Standalone animation pack added via GitHub link, Nexus Mods directory, or local `.zip` / `.7z` archive — with transitions, speed tiers, Auto-Mode, pullout/climax, and furniture/vehicle detection.
- **Natural Contact & Whole-Scene Positioning (`/`):** Automatic alignment for kissing, oral, handjobs (including two-handed), and penetration; planted feet with leg collision avoidance; fingertip surface alignment; whole-scene Move & Position Editor (shift all actors together or fine-tune any single actor in 6-DOF); and strand-hair baldness & floor collision fixes.
- **Physiology Engine (`OCum`, `OSweat` / `OBlush`, `OInflation`) & Staged Undressing (VSU):** Verified GTA VI 1.0.2.1 PTFX climax effects & looped skin drips, sweat/blush buildup, inflation, water-wash cleanup, and underwear-aware staged undressing with layered redressing.
- **PPA (Procedural Penis Animations) & 3D Body Physics:** Real-time 3D spring-damper inertia and relative gravity for breasts, glutes, belly, scrotum, and 6-segment shaft spline flex — with arousal-driven erection, afterglow softening, live thrust-impact coupling into partner soft tissue, procedural breathing, and orgasm body tremors.
- **Expressive Faces, Orgasm Overhaul & Auto-Eye Contact:** 3-phase climax expression arcs (onset surge → spasm peak with optional eye-roll → release & `Afterglow`), organic facial asymmetry, stamina-driven breathing, automatic partner eye-contact tracking, edging (`96%`), phase-preserving climax slow-motion, and directional 3D audio.
- **PhotoMode (`J`) & Studio Lighting (`U` / `Shift+U`):** Instant Freeze-Frame, frame-by-frame stepping, camera Dutch-angle roll, Depth of Field (DoF), live facial expression override, automatic scene-aware AutoLight, and custom movable studio lights.
- **Living World Systems:** **ONights** (autonomous background NPC scenes), **OCrime** (witness/police reactions), **Aftercare**, **Romance**, **Archive** (history & stats), **OEquip** (props), and **Vehicle scenes**.
- **Appearance, 37-Channel Body Morphs & Saved Characters (1:1):** Built-in undressing/redressing, 36 native body morphs + direct bone-level Breast Lift (`±200%`), "Don't get dirty" auto-cleaning (**no `BodyDetails.asi` required**), full **VicePeds (`F3`)** compatibility, and 1:1 NPC saving/spawning.
- **Cinematic Camera Director, First-Person POV & FreeCam (`C` / `'`):** 6 scene-aware shot archetypes with automatic Orgasm Hero Close-Up cuts, wall-collision pullback, handheld sway, eye-attached First-Person POV with horizon stabilization, FreeFly/Orbit FreeCam, mouse-wheel zoom, and AFK idle camera suppression.
- **Smart Scene Search (`K`) & Blind Hide-UI Navigation (`H`):** Multi-word search in any order, stage/pack/category filters (`R`), inline sequence expansion (`X`), Cast Presets, Compact UI mode, and full UI hiding (`H`) with blind `↑/↓` + `Enter` scene transitions.
- **12 UI Languages & In-Game Keybind Remapping:** English, Russian, French, German, Italian, Spanish, Portuguese, Polish, Korean, Japanese, Simplified Chinese, and Traditional Chinese — auto-detected from GTA VI or selectable in-game, with 6 settings tabs saved to `OStimGTA.ini`.
- **Multi-Loader & Mod Compatibility:** Works on **ViceHook** (`mods\`), **VISE** (`plugins\`, including `.vise-hot` shadow-copy hot-reload), and **Linux PengVIn** (`libostimgta.so`), alongside `Kerosene.asi`, `BodyDetails.asi`, `VISF`, `VicePeds`, and `BBC Mods`.

---

## Requirements

- **Grand Theft Auto VI (Xbox Series build `1.0.2.1`)** via **VODKA**, **Larp**, **VIctory**, **Darner**, or **Linux PengVIn**.
- **Mod Loader (one of the following):**
  - **ViceHook `>= 0.3.2`** — compatible with both official ViceHook `0.9.x` ([0x000NULL/vicehook](https://github.com/0x000NULL/vicehook/releases)) and the `0.3.4` fork included with Kerosene.
  - **VISE (VI Script Extender)** ([letilav0/VISE](https://github.com/letilav0/VISE/releases)) — install `OStimGTA.asi` and the `OStimGTA\` folder into VISE's `plugins\` directory and ensure `enable_overlay = true` is set in `vise.ini` (default on fresh VISE installs).
  - **PengVIn (Linux)** — build `libostimgta.so` via `./build_pengvin.sh` and copy `dist/pengvin/ostimgta/` + your `OStimGTA/` assets folder into PengVIn's `mods/` directory.
- **Standalone:** `BodyDetails.asi` and `Kerosene.asi` are not required (and 100% compatible if installed).

---

## Installation

> [!NOTE]
> **Upgrading from v1.5.x:** Older installers are no longer supported — download the latest release archive and run the new `OStimGTA_Installer.exe` (built with a clean native stub + signed PSF Python, no PyInstaller/UPX). Click **Install / Update** to update `OStimGTA.asi` and automatically generate contact data for your already-installed packs **without losing or re-downloading them**.

1. Download and extract the latest release archive from [**GitHub Releases**](https://github.com/charleskleinman/OStimGTA/releases/latest).
2. Run **`OStimGTA_Installer.exe`**.
3. Confirm the target folder — for **ViceHook** choose `mods\` (usually `%LOCALAPPDATA%\VODKA\mods`), or for **VISE** choose your runner's `plugins\` folder — and keep **"Install / update OStimGTA.asi"** checked.
4. Click **Install / Update** to install the plugin and base OStimNG pack. To add more animation packs, paste any GitHub pack link or pick a local `.zip` / `.7z` archive in the importer at the top of the window.
5. Launch GTA VI. `OStimGTA.ini` is created automatically on first run.

---

## Default Controls (65% Keyboard — Fully Rebindable In-Game)

### Idle (Out of Scene)
| Key | Action |
|---|---|
| `;` *(RU `Ж`)* — **Tap** | Open **Start Menu** (1P/2P/3P+, Cast Presets, Saved Characters, Appearance, Furniture, Settings) |
| `;` *(RU `Ж`)* — **Hold ≥ 1.0s** | Instant **1P Solo** scene |

### Active Scene
| Key | Action |
|---|---|
| `;` *(RU `Ж`)* | Toggle **Scene Menu** |
| `End` | End scene immediately |
| `'` *(RU `Э`)* | Toggle **FreeCam** (`Tab` / `O` — FreeFly ↔ Orbit; `WASD` / `Space` `E` / `Ctrl` `Q`; `Z`/`X` or `[`/`]` — FOV) |
| `C` *(RU `С`)* | Cycle **Cinematic Director → First-Person POV (per actor) → Off** (`Tab` / `O` — next cut / switch POV; `[`/`]` or wheel — FOV) |
| **Mouse Wheel** | Zoom camera in / out |
| `,` / `.` | Decrease / increase speed |
| `/` | Open / close **Move & Position Editor** (All Actors whole-scene shift or single-actor 6-DOF fine-tuning) |
| `K` | Open / close **Scene Search** (`R` — stage filter, `X` — expand sequence) |
| `L` | Toggle **Auto-Mode** |
| `P` | **Pullout / Climax** |
| `J` | Toggle **Freeze-Frame PhotoMode** |
| `U` / `Shift+U` | Cycle **AutoLight** (`Off / Auto / On`) / open **Photo & Lighting Studio** |
| `-` | Show / hide HUD |
| `H` | Hide / show **All OStim UI** (menus + HUD + hints; supports blind `↑/↓` + `Enter` navigation) |

Menu navigation: Arrow keys, `Enter` — confirm, `Backspace` / `Esc` — back / close.

---

## Changelog

### Latest Updates (`main` / post-v5.0.0)
- **Block 1 — Physiology Engine & VSU Staged Undressing:** Added `OCum` (verified GTA VI 1.0.2.1 PTFX hashes, looped climax bursts & persistent skin drips), `OSweat`, `OBlush`, `OInflation`, water-wash cleanup, and underwear-aware VSU staged undressing with layered redressing & anatomy cleanup.
- **Block 2 — PhotoMode & Studio Lighting:** Added Freeze-Frame (`J`), frame stepping, camera roll, Depth of Field (DoF), live facial override, AutoLight (`U`), and Custom Studio Lights (`Shift+U`).
- **Block 5 — Living World Systems:** Added `ONights` (autonomous background NPC scenes), `OCrime`, `Aftercare`, `Romance`, `Archive`, `OEquip`, and `Vehicle scenes`.
- **VISE & Linux PengVIn Support:** Added full **VISE** support (`plugins\` detection, `.vise-hot` shadow-copy normalization, installer auto-detection) and fixed native Linux **PengVIn** (`libostimgta.so`) build.
- **Whole-Scene Move & Position (`/`), POV & Erection Fixes:** Added All-Actors whole-scene shifting, fixed POV input lag with IAT-resilient mouse/wheel fallback, fixed `-0.000 m / -0.0 deg` display noise, fixed erection gate for externally undressed male peds, and fixed manual/AutoMode pullout climax triggering.
- **Installer v5.0.0.1:** Rebuilt `OStimGTA_Installer.exe` without PyInstaller/UPX (native stub + signed PSF Python) for cleaner antivirus compatibility.

### v5.0.0
- **Facial & Orgasm Overhaul + Auto-Eye Contact:** 3-phase climax expressions, pre-climax edge tension (`78–100%`), `Afterglow` (`7.5s`), organic L/R facial asymmetry, stamina breathing, and automatic partner eye-contact tracking.
- **PPA (Procedural Penis Animations) & Procedural Breathing/Tremors:** 6-segment 3D spring-damper shaft solver with arousal-driven erection, live thrust coupling into partner soft tissue, chest/belly breathing, and climax body tremors.
- **Edging, Climax Slow-Motion & Stamina Pacing:** Optional 96% edging hold, phase-preserving climax slow-motion (`0.56×`), `AFTERGLOW`, and stamina pacing.
- **Cinematic Camera Director & First-Person POV (`C`):** 6 shot archetypes, Orgasm Hero Close-Up cuts, wall-collision pullback, handheld sway, and eye-attached First-Person POV.
- **UI Overhaul, 37-Channel Body Morphs & VicePeds Compatibility:** Aspect-correct panels, Compact UI, Hide All UI (`H`), Cast Presets, 36 native morphs + direct Breast Lift (`±200%`), and full VicePeds (`F3`) support.

<details>
<summary>Older versions (v2.1.5 — v1.5.0)</summary>

- **v2.1.5:** Strand-hair head-tilt baldness fix (`enableHairBaldFix`) while keeping GPU `smh_sim` active.
- **v2.1.0:** Real-time 3D soft-tissue body physics for breasts, glutes, belly, and scrotum.
- **v2.0.0:** Redesigned Installer & Universal Pack Importer, baked contact maps, planted feet, oral/handjob/penetration overhaul, 8-actor facial expressions, smart Scene Search (`K`), and "Don't Get Dirty".
- **v1.5.1:** Inline-hook compatibility with `VISF`, `BBC Mods`, and third-party plugins.
- **v1.5.0:** Reworked facial emotions, oral/handjob targeting, unlocked FreeCam downward pitch, and ground-height auto-lift.

</details>

---

## Community, Contributing & Support

- **Need help or looking for official mod pages?** See [SUPPORT.md](SUPPORT.md).
- **Want to contribute code, fixes, or translations?** See [CONTRIBUTING.md](CONTRIBUTING.md).
- **Reporting a security issue?** See [SECURITY.md](SECURITY.md).
- **Community standards:** [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

---

## License & Credits

OStimGTA is released under the **GNU General Public License v3.0** ([LICENSE](LICENSE)).  
See [NOTICE.md](NOTICE.md) for full third-party licenses and credits:
- **ViceHook** (Ethan Aldrich), **GTA VI NativeDB** (`modpapi/scripthook-vi`), **Kerosene** (ACDevkit)
- Open-license animation packs: **OStim Standalone / OStimNG** (VersuchDrei, Sairion350, Qudix, Ace, Moon, Gus Crow, Keed) and **OARE** (`acepleiades`, Frolique).
