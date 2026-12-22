# OStimGTA v2.1.5 — OStim Standalone for Grand Theft Auto VI (1.0.2.1)

**OStimGTA** is a plugin for **Grand Theft Auto VI (Xbox Series build `1.0.2.1` under VODKA / Larp / VIctory / Darner)** that brings the **OStim Standalone** animation framework into GTA VI — complete with smooth real-time character animations, realistic body contact, expressive faces, 3D audio, undressing & anatomy customization, saved actors, FreeCam, and a full in-game interface.

> **18+ Adult-Only Modification.** Minors, animals, and dead NPCs are automatically excluded from all scenes.  
> **Clean Distribution:** No animation packs are bundled in the archive. The included `OStimGTA_Installer.exe` sets up the open-license OStimNG base automatically and lets you import any OStim Standalone animation pack from a GitHub link or a local `.zip` / `.7z` archive.

*[Читать описание на русском ниже ↓](#краткое-описание-на-русском)*

---

## Features

- **1P, 2P & 3P+ Scenes with Universal Pack Importer:** Supports the base OStimNG scene library plus any OStim Standalone animation pack you add via GitHub link or local `.zip` / `.7z` archive — with transitions, speed tiers, Auto-Mode, pullout/climax, and furniture detection.
- **Natural Contact & Movement:** Automatic alignment for kissing, oral, handjobs (including two-handed), and penetration; planted feet with leg collision avoidance; fingertip surface alignment for solo and partner touch; natural body deformations and hair floor collision.
- **Expressive Faces & 3D Sound:** Full facial animation driven by OStim expression profiles and live scene intensity (up to 8 actors at once) paired with directional 3D audio.
- **Appearance, Undressing & Anatomy Menu:** Built-in undressing/redressing, body anatomy customization with presets, and an automatic "Don't get dirty" option that keeps characters clean from ground dirt and smudges — **no `BodyDetails.asi` required**.
- **Saved Characters (1:1):** Save any NPC you like with their exact look and drop them into any active or new scene.
- **Smart Scene Search (`K`):** Search by words in any order, filter by category, pack, or scene stage (`First` / `Middle` / `Endings`), and expand multi-step scene sequences inline (`X`).
- **FreeCam & Camera Controls:** Smooth FreeFly and Orbit FreeCam (`'`) with unrestricted downward pitch, mouse-wheel zoom in normal camera, and AFK idle camera suppression.
- **12 UI Languages:** English, Russian, French, German, Italian, Spanish, Portuguese, Polish, Korean, Japanese, Simplified Chinese, and Traditional Chinese — auto-detected from GTA VI or selectable in-game.
- **In-Game Settings & Keybind Remapping:** 6 settings tabs with live keybind remapping saved to `OStimGTA.ini`.
- **Full Mod Compatibility:** Works alongside `Kerosene.asi`, `BodyDetails.asi`, `VISF`, `BBC Mods`, and other ViceHook plugins, and survives `Insert` hot-reload.

---

## Requirements

- **Grand Theft Auto VI (Xbox Series build `1.0.2.1`)** via **VODKA**, **Larp**, **VIctory**, or **Darner**.
- **ViceHook `>= 0.3.2`** — compatible with both official ViceHook `0.9.x` ([0x000NULL/vicehook](https://github.com/0x000NULL/vicehook/releases)) and the `0.3.4` fork included with Kerosene.
- **Standalone:** `BodyDetails.asi` and `Kerosene.asi` are not required (and 100% compatible if installed).

---

## Installation

> **Upgrading from v1.5.x:** Older installers are no longer supported — download the new `OStimGTA_v2.1.5.zip` and run the new `OStimGTA_Installer.exe`. Click **Install / Update** to update `OStimGTA.asi` and automatically generate contact data for your already-installed packs **without losing or re-downloading them**. (Only check *"Re-convert from scratch"* or import new packs if you want to rebuild your pack library.)

1. Extract `OStimGTA_v2.1.5.zip` to any folder.
2. Run **`OStimGTA_Installer.exe`**.
3. Confirm the auto-detected `mods\` folder (usually `%LOCALAPPDATA%\VODKA\mods`) and keep **"Install / update OStimGTA.asi"** checked.
4. Click **Install / Update** to install the plugin and base OStimNG pack. To add more animation packs, paste any GitHub pack link or pick a local `.zip` / `.7z` archive in the importer at the top of the window.
5. Launch GTA VI. `OStimGTA.ini` is created automatically on first run.

---

## Default Controls (65% Keyboard — Fully Rebindable In-Game)

### Idle (Out of Scene)
| Key | Action |
|---|---|
| `;` *(RU `Ж`)* — **Tap** | Open **Start Menu** (start 1P/2P/3P+, Saved Characters, Appearance, Furniture, Settings) |
| `;` *(RU `Ж`)* — **Hold ≥ 1.0s** | Instant **1P Solo** scene |

### Active Scene
| Key | Action |
|---|---|
| `;` *(RU `Ж`)* | Toggle **Scene Menu** |
| `End` | End scene immediately |
| `'` *(RU `Э`)* | Toggle **FreeCam** (`Tab` / `O` — FreeFly ↔ Orbit; `WASD` / `Space` `E` / `Ctrl` `Q`; `Z`/`X` or `[`/`]` — FOV) |
| **Mouse Wheel** | Zoom camera in / out |
| `,` / `.` | Decrease / increase speed |
| `/` | Open / close **Position Alignment & Angle Editor** |
| `K` | Open / close **Scene Search** (`R` — stage filter, `X` — expand sequence) |
| `L` | Toggle **Auto-Mode** |
| `P` | **Pullout / Climax** |
| `-` | Show / hide HUD |

Menu navigation: Arrow keys, `Enter` — confirm, `Backspace` / `Esc` — back / close.

---

## License & Credits

OStimGTA is released under the **GNU General Public License v3.0** ([LICENSE](LICENSE)).  
See [NOTICE.md](NOTICE.md) for full third-party licenses and credits:
- **ViceHook** (Ethan Aldrich), **GTA VI NativeDB** (`modpapi/scripthook-vi`), **Kerosene** (ACDevkit)
- Open-license animation packs: **OStim Standalone / OStimNG** (VersuchDrei, Sairion350, Qudix, Ace, Moon, Gus Crow, Keed) and **OARE** (`acepleiades`, Frolique).

---

## Краткое описание на русском

**OStimGTA v2.1.5** — плагин для **GTA VI (Xbox Series `1.0.2.1` под VODKA / Larp / VIctory / Darner)**, добавляющий систему сцен **OStim Standalone** с плавными анимациями, естественными касаниями, живой мимикой, 3D-звуком, раздеванием, настройкой внешности, сохранением актёров, свободной камерой и полным внутриигровым меню.

### Основные возможности
- **Сцены 1P, 2P и 3P+ и универсальный импорт паков:** встроенная база OStimNG и возможность подключить любой пак анимаций OStim Standalone по ссылке на GitHub или из локального `.zip`/`.7z` архива. Поддержка переходов, скоростей, авто-режима и мебели.
- **Естественные контакты и движения:** автоматическая подгонка поцелуев, оральных сцен, ручной стимуляции (включая двумя руками) и проникновения; устойчивые стопы без прохождения ног сквозь партнёра; точные касания пальцами в соло- и парных сценах; естественные изгибы тела и физика волос с учётом пола.
- **Живая мимика и 3D-звук:** полноценные эмоции лица для всех участников сцены (до 8 актёров одновременно) и объёмное озвучивание.
- **Внешность, анатомия и чистота кожи:** встроенное меню раздевания и анатомии с пресетами, а также опция «Не пачкаться», автоматически убирающая грязь от земли и поверхностей во время сцен — **`BodyDetails.asi` не требуется**.
- **Сохранение актёров 1:1:** сохраняйте любых понравившихся NPC и подставляйте их в любые сцены.
- **Умный поиск сцен (`K`):** поиск по словам в любом порядке, фильтры по категориям, пакам и стадиям сцен (`Начало` / `Середина` / `Финал` по клавише `R`), раскрытие цепочек сцен прямо в списке (`X`).
- **Свободная камера (`'`)** с полным обзором вниз, зумом колесом мыши в обычной камере и отключением AFK-облёта.
- **12 языков интерфейса** с автоопределением языка игры (включая русский) и переназначением всех клавиш в игре.
- **Строго 18+:** несовершеннолетние, животные и мёртвые NPC автоматически исключаются.

### Установка и обновление
> **Обновление с v1.5.x:** старые лаунчеры больше не поддерживаются — скачайте новый `OStimGTA_v2.1.5.zip` и запустите новый `OStimGTA_Installer.exe`. Нажмите **«Установить / Обновить»**: установщик обновит `OStimGTA.asi` и автоматически рассчитает карту касаний для ваших уже установленных паков **без их удаления и повторного скачивания**.

1. Распакуйте `OStimGTA_v2.1.5.zip` в любую папку и запустите **`OStimGTA_Installer.exe`**.
2. Проверьте папку модов (обычно `%LOCALAPPDATA%\VODKA\mods`) и оставьте галочку **«Установить / обновить OStimGTA.asi»**.
3. Нажмите **«Установить / Обновить»** — установщик поставит плагин и базу OStimNG. Дополнительные паки можно добавить в любое время через импортёр в верхней части окна (по ссылке на GitHub или из `.zip`/`.7z`).
4. Запустите GTA VI.

---

## Changelog

### v2.1.5
- **Strand-Hair Head-Tilt Baldness Fix (enabled by default):** Fixes the bald-spot bug on loose/unpinned strand hair (`smh`) during bent-over, tilted, and inverted head poses — **while keeping full GPU hair physics (`smh_sim`) active**. Injects Frame-N `SKEL_Head`-locked anatomical cranium & occiput shield colliders, positively inflates head capsules with high crown friction and swept-motion damping (while strictly preserving floor collision spheres), and expands the FP16 quantization bounding box (`UpdateBBox`) so loose hanging strands never clamp against box walls. Toggleable in-game under **Settings → General → Hair baldness fix** (`enableHairBaldFix`).

### v2.1.5 (RU)
- **Фикс лысины волос при наклонах головы (включён по умолчанию):** исправляет проплешину на распущенных волосах (`smh`) при сильных наклонах и перевёрнутых позах головы — **без отключения живой GPU-физики волос (`smh_sim`)**. Добавляет привязанные к текущему кадру `SKEL_Head` анатомические защитные сферы черепа и затылка, расширяет коллайдеры головы с повышенным трением на макушке и сглаживанием резких рывков (с сохранением коллайдера пола), а также расширяет ограничивающий бокс квантования (`UpdateBBox`). Переключается в игре в **Настройки → Общие → Фикс лысины волос** (`enableHairBaldFix`).

### v2.1.0
- **Real-Time 3D Body Physics:** Added a framerate-independent 3D spring-damper and relative-gravity soft-tissue physics solver for breasts (`SEC_L/R_Full_Breast`), glutes (`MH_L/R_Butt`), belly (`BM_Stomach` / `BM_Stomach_low`), and male scrotum (`MH_C_Scrotum`). Automatically adapts to live body morph scales, preserves sculpted standing posture while responding naturally to bending/supine gravity and thrust inertia, and adds **Body physics** / **Body physics strength** controls to Settings → General (`enableBodyPhysics`, `bodyPhysicsStrength`).

### v2.1.0 (RU)
- **Реалистичная 3D-физика тел:** добавлен независимый от FPS пружинно-демпферный солвер физики мягких тканей с относительной гравитацией для груди (`SEC_L/R_Full_Breast`), ягодиц (`MH_L/R_Butt`), живота (`BM_Stomach` / `BM_Stomach_low`) и мошонки (`MH_C_Scrotum`). Автоматически подстраивается под морфы тела, сохраняет естественную форму стоя и реагирует на наклон/позу лёжа и инерцию движений. В Настройки → Общие добавлены пункты **«Физика тел»** и **«Сила физики тел»** (`enableBodyPhysics`, `bodyPhysicsStrength`).

### v2.0.0
- **Redesigned Installer & Universal Pack Importer:** Completely reworked pack loading interface — paste any GitHub repository link or pick any local `.zip` / `.7z` OStim Standalone archive to import and convert automatically. Existing v1.5.x packs are preserved on update while automatically generating contact maps. *(Old installers are no longer supported — download the new v2.0.0 installer.)*
- **Natural Contact & Positioning:** Added head/neck alignment for kissing and oral scenes, planted feet with leg collision avoidance (no leg snapping or clipping through partners), fingertip surface alignment for solo and partner touch, baked contact maps for smooth hand placement (including 1P solo scenes and hand-holding), gentler partner auto-resizing (configurable, default 8%), and smooth ground-height transitions between stages.
- **Oral, Handjob, Penetration & Anatomy Overhaul:** Reworked penetration alignment to match GTA VI anatomy, centered oral aiming with chin/jaw clip prevention and smooth tracking, full multi-hand support for two-handed and 3P handjobs, cleaner scrotum placement, natural wrist/forearm rotation, and organic body deformation curves.
- **Facial Expressions:** Added native OStim facial expression profile support for up to 8 simultaneous actors.
- **Smarter Scene Search (`K`):** Multi-word search in any order, stage filtering (`First` / `Middle` / `Endings` via `R`), inline expandable scene chains (`X`), pack match counters, and cleaner name display.
- **"Don't Get Dirty" & Quality of Life:** Added automatic dirt/mud cleaning during scenes (toggleable in Settings), improved FreeCam downward look responsiveness, fixed occasional missing anatomy textures when swapping actors mid-scene, and added future game-update compatibility support.

### v2.0.0 (RU)
- **Переработан установщик и добавлен универсальный импорт паков:** полностью обновлён интерфейс загрузки модов — теперь можно подключить любой пак OStim Standalone по ссылке на GitHub или из локального архива `.zip`/`.7z`. Установленные в v1.5.x паки сохраняются при обновлении с автоматическим расчётом карты касаний. *(Старые лаунчеры больше не поддерживаются — необходимо скачать новый.)*
- **Естественные контакты и позы:** добавлена подгонка головы и шеи для поцелуев и оральных сцен, устойчивые стопы без прохождения ног сквозь партнёра и без рывков на каждом движении, точное прилегание пальцев к телу в соло- и парных сценах, предрасчёт карты касаний (включая соло-сцены и держание за руки), более аккуратное масштабирование роста партнёров (по умолчанию до 8%) и плавные переходы высоты пола при смене стадий.
- **Улучшения оральных сцен, хендджоба, проникновения и анатомии:** переработана точность наведения при проникновении под анатомию GTA VI, отцентрировано наведение в оральных сценах с защитой от выпирания через подбородок и более быстрой реакцией, добавлена работа со всеми руками при стимуляции двумя руками и в 3P, улучшено положение мошонки, естественный поворот запястий и плавные деформации тела.
- **Эмоции лица:** добавлена поддержка нативных профилей выражений лица OStim с работой до 8 актёров одновременно.
- **Улучшенный поиск сцен (`K`):** поиск по словам в любом порядке, фильтр стадий (`Начало` / `Середина` / `Финал` на `R`), раскрытие цепочек сцен прямо в списке (`X`), счётчики совпадений по пакам и аккуратное отображение длинных названий.
- **Опция «Не пачкаться» и исправления:** добавлена автоматическая очистка грязи и потёртостей с актёров во время сцен, улучшен наклон камеры вниз, исправлено редкое пропадание текстур анатомии при замене актёра и добавлена защита совместимости для будущих обновлений игры.

### v1.5.1
- Fixed compatibility with `VISF`, `BBC Mods`, and other third-party mods using inline hooks.
- Исправлена совместимость с `VISF`, `BBC Mods` и другими сторонними модами с inline-хуками.

### v1.5.0
- Completely reworked facial emotions (thanks to VISF), fixed oral/handjob targeting and mouth opening, unlocked FreeCam downward pitch, and added automatic ground-height lift.
- Полностью переработаны эмоции лица (спасибо VISF), исправлены оральные и ручные сцены, снят лимит наклона FreeCam вниз и добавлен авто-подъём от провала в землю.
