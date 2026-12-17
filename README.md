# OStimGTA v1.5.1 — OStim Standalone for Grand Theft Auto VI (1.0.2.1)

**OStimGTA** is a native C++20 ViceHook plugin for **Grand Theft Auto VI (Xbox Series build `1.0.2.1`)** running under **VODKA / Larp / VIctory / Darner**. It brings the **OStim Standalone** scene graph, real-time `.oanim` skeleton retargeting engine, 3D XAudio2 sound mixer, native facial animation, safe MetaPed undressing/anatomy customization, saved actors, FreeCam, and a full 2D overlay UI to GTA VI.

> **18+ Adult-Only Modification.** OStimGTA automatically blocks minors, animals, and dead peds from being selected or participating in any scene.  
> **Clean Distribution:** This release contains **no** bundled third-party animation packs. `OStimGTA_Installer.exe` downloads official packs directly from their original GitHub pages and converts them locally on your PC.

*[Читать краткое описание на русском ниже ↓](#краткое-описание-на-русском)*

---

## Features

- **Up to 5,504 Scenes Across 10 Animation Packs (`1P` / `2P` / `3P+`):** Full OStim Standalone scene graph, actions, transitions, BFS navigation, speed tiers (`S1..SN`), Auto-Mode (AI Director), pullout/climax handling, and LOS furniture scanner.
- **12 UI Languages with Auto-Detection:** English, Russian, French, German, Italian, Spanish, Portuguese, Polish, Korean, Japanese, Simplified Chinese, and Traditional Chinese — automatically matched to your GTA VI language (`language=auto`) or selectable in-game.
- **Appearance & Anatomy Customization (`APPEARANCE_MENU`) + Presets:** Built-in safe MetaPed undressing/redressing and anatomy toggles (female nipples, areola styles, genital packs, pubic styles; male genitals & pubic styles) with presets and persistence — **no `BodyDetails.asi` required**.
- **1:1 Saved Actors & Actor Swapping (`ACTORS_MENU`):** Save favorite NPCs/peds with their full MetaPed appearance and swap them 1:1 into active or new scenes.
- **6-Tab In-Game Settings & Live Keybind Remapping (`KEYBINDS_MENU`):** Configure Gameplay, Undressing, Excitement/Auto-Mode, Audio, Facial/Camera, HUD, and rebind any hotkey directly in-game (saved to `OStimGTA.ini`).
- **Scene Search Browser (`K`):** Search scenes by name and filter by category/pack with persistent filter and scroll state.
- **FreeCam (FreeFly / Orbit) + Normal Camera Zoom:** Smooth FreeFly/Orbit camera with speed & FOV control, mouse wheel zoom in normal third-person camera, and automatic suppression of GTA VI's AFK cinematic idle camera.
- **Real-Time Skeleton Retargeting, Hair Floor Collider & Cloth Stabilization:** Process-persistent hooks on `SkeletonPose`, `PoseJob`, and `CopyJob` with soft-tissue & clothing stabilization, floor collider for hair physics, `Watch_Root` wrist re-attachment, dynamic `sosBend` (`-10..+9`), 6-DOF per-scene alignment (`alignment.json`), and native GTA VI facial moods + eye/tongue animation.
- **Full Compatibility & `Insert` Hot-Reload:** Works cleanly alongside `Kerosene.asi`, `BodyDetails.asi`, and other ViceHook plugins, and survives ViceHook's `Insert` hot-reload.

---

## Requirements

- **Grand Theft Auto VI (Xbox Series build `1.0.2.1`)** running via **VODKA**, **Larp**, **VIctory**, or **Darner**.
- **ViceHook `>= 0.3.2`** — compatible with both official ViceHook `0.9.x` ([0x000NULL/vicehook](https://github.com/0x000NULL/vicehook/releases)) and the `0.3.4` fork included with Kerosene.
- **Standalone:** Does **not** require `BodyDetails.asi` or `Kerosene.asi`, while remaining 100% compatible if you use them.

---

## Installation

### 1-Click Installation (Recommended)
1. Extract the release archive to any folder.
2. Run **`OStimGTA_Installer.exe`**.
3. Verify the auto-detected `mods\` folder (e.g., `%LOCALAPPDATA%\VODKA\mods`) and ensure **"Install / update OStimGTA.asi"** is checked.
4. Select **OStimNG Base** (required) plus any optional animation packs you want (up to 10 packs / 5,504 scenes), or import local `.zip`/`.7z` archives.
5. Click **Install** — the installer downloads the selected packs directly from their official sources and converts them into `mods\OStimGTA\`.
6. Launch GTA VI. `OStimGTA.ini` is generated automatically next to `OStimGTA.asi` on first run.

### Manual / Developer Setup (Python CLI)
If you are building from source or converting custom Skyrim OStim packs manually:
```bat
build.bat
python tools\convert_ostim.py --ostim-root "C:\Path\To\YourOStimPack" --out "dist\OStimGTA"
deploy.bat
```
`deploy.bat` deploys `OStimGTA.asi` and `dist\OStimGTA\` to `%LOCALAPPDATA%\VODKA\mods`. If the game is already running, press `Insert` to hot-reload ViceHook plugins.

---

## Default Controls (65% Keyboard Layout — No Numpad)

All hotkeys can be rebound in-game via **Settings → Keybinds (`KEYBINDS_MENU`)** or in `OStimGTA.ini`. Defaults are chosen to avoid conflicts with VODKA (`F5–F10`), Kerosene (`F2–F4`, `F11–F12`), ViceHook (`` ` ``, `Insert`), and BodyDetails (`\`, `[`, `]`, `Del`, `PgUp`, `PgDn`, `Home`).

### Idle (Out of Scene)
| Key | Action |
|---|---|
| `;` *(RU `Ж`)* — **Tap** | Open **Start Menu** (start 2P/3P+/1P, Saved Actors, Appearance, Furniture, Settings) |
| `;` *(RU `Ж`)* — **Hold ≥ 1.0s** | Instant **1P Solo** scene |
| `Right Alt + ;` | Dump player skeleton to `OStimGTA_skeleton_dump.json` |

### Active Scene *(in-scene hotkeys only)*
| Key | Action |
|---|---|
| `;` *(RU `Ж`)* | Toggle **Scene Menu** (graph transitions, quick actions, Actors/Appearance/Settings) |
| `End` | End scene immediately (and redress actors if `redressOnEnd=true`) |
| `'` *(RU `Э`)* | Toggle **FreeCam** (`FreeFly` ↔ `Off`) |
| `Tab` or `O` *(in FreeCam)* | Switch FreeCam mode **`FreeFly` ↔ `Orbit`** |
| `WASD` / `Space` `E` (up) / `Ctrl` `Q` (down) | Move FreeCam (`Shift` = 3x faster, `Alt` = 0.25x slower) |
| `Z` / `X` or `[` / `]` *(in FreeCam)* | Decrease / increase FreeCam FOV |
| **Mouse Wheel** *(normal camera)* | Zoom camera in / out during a scene |
| `,` / `.` | Decrease / increase animation speed (`S1..SN`) |
| `/` | Open / close **6-DOF Alignment Editor + Penis Angle (`SoS -10..+9`)** |
| `K` | Open / close **Scene Search Browser** (name & category filters) |
| `L` | Toggle **Auto-Mode (AI Director)** |
| `P` | **Pullout / Climax** |
| `-` | Show / hide HUD (excitement bars & key hints) |

### Menu Navigation
- `↑` / `↓` — Move selection
- `←` / `→` — Switch tabs, adjust sliders/values
- `Enter` — Confirm / transition
- `Backspace` / `Esc` — Back / close menu

---

## Configuration & Troubleshooting

- **`OStimGTA.ini`** (next to `OStimGTA.asi`): Stores `[Keys]`, `[Gameplay]`, `[Undressing]`, `[Appearance]`, `[Excitement]`, `[AutoMode]`, `[Audio]`, `[Facial]`, `[Camera]`, `[HUD]`, and `[Paths]`.
- **`OStimGTA\alignment.json`**: Stores per-scene 6-DOF actor offsets and `sosBend`.
- **`ViceHook.log`** (in your `mods\` folder): Look for `[OStimGTA]` lines to verify initialization, loaded scene count, and audio status.
- **Unsupported build warning:** Ensure you are running GTA VI Xbox Series build `1.0.2.1` (PE timestamp `1794606036`, image size `0x0B06D000`).

---

## License & Credits

OStimGTA is released under the **GNU General Public License v3.0** ([LICENSE](LICENSE)).  
See [NOTICE.md](NOTICE.md) for full third-party licenses and credits (ViceHook, GTA VI NativeDB, Kerosene, OStimNG, and all animation pack authors/porters).

---

## Краткое описание на русском

**OStimGTA v1.5.1** — нативный C++20 плагин ViceHook для **GTA VI (сборка Xbox Series `1.0.2.1` под VODKA / Larp / VIctory / Darner)**, переносящий граф сцен OStim Standalone, ретаргетинг скелета `.oanim`, 3D-аудио (XAudio2), нативную мимику, безопасное раздевание и кастомизацию анатомии MetaPed.

### Основные возможности
- **До 5 504 сцен из 10 паков анимаций**, поддержка сцен **1P / 2P / 3P+**, авто-режим (AI Director) и сканер мебели.
- **12 языков интерфейса** с автоопределением языка GTA VI (включая русский).
- **Настройка анатомии (`APPEARANCE_MENU`) + пресеты** — не требует `BodyDetails.asi`, но полностью с ним совместим.
- **Сохранение и замена актёров 1:1 (`ACTORS_MENU`)**.
- **6 вкладок настроек** и **переназначение клавиш прямо в игре (`KEYBINDS_MENU`)**.
- **Поиск сцен по названию (`K`)** с фильтрами и сохранением состояния.
- **Свободная камера FreeCam (FreeFly / Orbit)** + **зум колесом мыши в обычной камере** и подавление AFK-облёта.
- **Физика/коллайдер волос с полом**, стабилизация мягких тканей и одежды, 6-DOF выравнивание (`/`) и настройка угла `SoS` (`-10..+9`).
- **Строго 18+:** автоматическая фильтрация несовершеннолетних, животных и мёртвых педов.

### Требования и установка в 1 клик
- **Требования:** GTA VI Xbox Series `1.0.2.1` (VODKA / Larp / VIctory / Darner) и **ViceHook `>= 0.3.2`** (совместим с официальным `0.9.x` и форком `0.3.4` из Kerosene; `BodyDetails.asi` и `Kerosene.asi` не обязательны).
- **Установка:** распакуйте архив и запустите **`OStimGTA_Installer.exe`**. Установщик сам найдёт папку `mods\` (например, `%LOCALAPPDATA%\VODKA\mods`), скопирует `OStimGTA.asi`, скачает выбранные вами паки напрямую с официальных страниц GitHub и сконвертирует их в `mods\OStimGTA\`.
- **Клавиши по умолчанию:** `;` *(Ж)* — меню / старт (удержание 1 сек — соло 1P), `End` — завершить сцену, `'` *(Э)* — FreeCam (`Tab`/`O` — FreeFly/Orbit), колесо мыши — зум в обычной камере, `,` / `.` — скорость, `/` — выравнивание 6-DOF + SoS, `K` — поиск сцен, `L` — авто-режим, `P` — Pullout/Climax, `-` — скрыть HUD.

---

## Changelog

- **v1.5.1:** Fixed compatibility with `VISF`, `BBC Mods`, and other third-party mods using `E9`/`FF 25` inline hooks — safe hook chaining over `E9` relays and detoured-prologue support during skeleton and MetaPed initialization.
- **v1.5.1:** Исправлена совместимость с `VISF`, `BBC Mods` и любыми сторонними модами с `E9`/`FF 25`-хуками — безопасный chaining поверх `E9` relay и поддержка detoured-прологов при инициализации скелета и MetaPed.
- **v1.5.0:** Completely reworked 44-DOF native FaceEngine facial emotions (thanks to VISF for the crExpressions::ProcessAll discovery), fixed oral/blowjob & handjob targeting + mouth opening, unlocked FreeCam downward pitch, and added one-shot auto ground-floor lift.
- **v1.5.0:** Полностью переработаны нативные 44-DOF эмоции лица (благодарность VISF за находку crExpressions::ProcessAll), исправлены оральные сцены (blowjob) и раскрытие рта, наведение handjob, снято ограничение наклона FreeCam вниз и добавлен авто-подъём сцены от провала в землю.
