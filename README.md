# OStimGTA v5.0.0 — OStim Standalone for Grand Theft Auto VI (1.0.2.1)

**OStimGTA** is a plugin for **Grand Theft Auto VI (Xbox Series build `1.0.2.1` under VODKA / Larp / VIctory / Darner)** that brings the **OStim Standalone** animation framework into GTA VI — complete with smooth real-time character animations, realistic body contact, expressive faces, 3D audio, undressing & anatomy customization, saved actors, FreeCam, and a full in-game interface.

> **18+ Adult-Only Modification.** Minors, animals, and dead NPCs are automatically excluded from all scenes.  
> **Clean Distribution:** No animation packs are bundled in the archive. The included `OStimGTA_Installer.exe` sets up the open-license OStimNG base automatically and lets you import any OStim Standalone animation pack from a GitHub link or a local `.zip` / `.7z` archive.

*[Читать описание на русском ниже ↓](#краткое-описание-на-русском)*

---

## Features

- **1P, 2P & 3P+ Scenes with Universal Pack Importer:** Supports the base OStimNG scene library plus any OStim Standalone animation pack you add via GitHub link or local `.zip` / `.7z` archive — with transitions, speed tiers, Auto-Mode, pullout/climax, and furniture detection.
- **Natural Contact & Movement:** Automatic alignment for kissing, oral, handjobs (including two-handed), and penetration; planted feet with leg collision avoidance; fingertip surface alignment for solo and partner touch; natural body deformations and hair floor collision.
- **Expressive Faces, Orgasm Overhaul & Auto-Eye Contact:** Multi-phase climax animation arcs (onset surge, peak spasms with optional eye-roll, release, and post-orgasm afterglow), organic facial asymmetry, stamina-driven breathing, and automatic partner eye-contact tracking — paired with directional 3D audio.
- **PPA (Procedural Penis Animations) & Body Physics:** Real-time 3D spring-damper inertia, gravity, smooth arousal-driven erection and afterglow softening, multi-segment spline flex, live penetration-depth/thrust-impact coupling into partner soft tissue, plus procedural chest/belly breathing and orgasm body tremors.
- **Edging, Climax Slow-Mo & Stamina Pacing:** Optional edging hold at 96% excitement, smooth phase-preserving climax slow-motion, post-orgasm afterglow cooldown, and actor stamina/fatigue pacing.
- **Appearance, Undressing & Anatomy Menu:** Built-in undressing/redressing, body anatomy customization with presets, and an automatic "Don't get dirty" option that keeps characters clean from ground dirt and smudges — **no `BodyDetails.asi` required**.
- **Saved Characters (1:1):** Save any NPC you like with their exact look and drop them into any active or new scene.
- **Smart Scene Search (`K`):** Search by words in any order, filter by category, pack, or scene stage (`First` / `Middle` / `Endings`), and expand multi-step scene sequences inline (`X`).
- **Cinematic Camera Director, First-Person POV & FreeCam:** Automatic OStim-style Cinematic Director (`C`) with 6 scene-aware shot archetypes, automatic Orgasm Hero Close-Up cuts, wall-collision avoidance, handheld sway, and First-Person POV attached to any actor's eyes — alongside FreeFly/Orbit FreeCam (`'`), mouse-wheel zoom, and AFK idle camera suppression.
- **12 UI Languages:** English, Russian, French, German, Italian, Spanish, Portuguese, Polish, Korean, Japanese, Simplified Chinese, and Traditional Chinese — auto-detected from GTA VI or selectable in-game.
- **In-Game Settings & Keybind Remapping:** 6 settings tabs with live keybind remapping saved to `OStimGTA.ini`.
- **Full Mod Compatibility:** Works alongside `Kerosene.asi`, `BodyDetails.asi`, `VISF`, `BBC Mods`, and other ViceHook plugins, and survives `Insert` hot-reload.

---

## Requirements

- **Grand Theft Auto VI (Xbox Series build `1.0.2.1`)** via **VODKA**, **Larp**, **VIctory**, or **Darner**.
- **ViceHook `>= 0.3.2`** — compatible with both official ViceHook `0.9.x` ([0x000NULL/vicehook](https://github.com/0x000NULL/vicehook/releases)) and the `0.3.4` fork included with Kerosene.
- **Standalone:** `BodyDetails.asi` and `Kerosene.asi` are not required (and 100% compatible if installed).

---

## Linux / PengVIn installation

Close the game, then run `bash install_pengvin.sh` with Git, GCC 11+, Python 3.11+, NumPy and Pillow installed. This builds a native `.so` using the installed PengVIn SDK and installs it under `title.mods` from PengVIn's `config.toml`. No Windows installer or ViceHook is needed.

The first install downloads and converts the OStimNG base pack. Later runs update the plugin without replacing existing packs or `OStimGTA.ini`. For a nonstandard installation set `PENGVIN_MODS` to the mods directory and `PENGVIN_SDK_INCLUDE` to the directory containing `pengvin_mod.h` (otherwise the bundled `pengvin/include/pengvin_mod.h` is used as a fallback). Enable OStimGTA in the launcher if previously disabled. Tap `;` in game to open the menu.

If installing a prebuilt PengVIn archive manually instead of running `install_pengvin.sh`, place the folder directly inside PengVIn's `mods/` directory (do not import only the `.so` file without its assets):

```text
<pengvin_mods>/
  ostimgta/
    mod.toml
    libostimgta.so
    OStimGTA/          # animations/, data/, icons/, sounds/, translations/
```

## Windows installation

> **Upgrading from v1.5.x:** Older installers are no longer supported — download the new `OStimGTA_v5.0.0.zip` and run the new `OStimGTA_Installer.exe`. Click **Install / Update** to update `OStimGTA.asi` and automatically generate contact data for your already-installed packs **without losing or re-downloading them**. (Only check *"Re-convert from scratch"* or import new packs if you want to rebuild your pack library.)

1. Extract `OStimGTA_v5.0.0.zip` to any folder.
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
| `C` *(RU `С`)* | Cycle **Cinematic Director → First-Person POV (per actor) → Off** (`Tab` / `O` — next cut / switch POV; `[`/`]` or wheel — FOV) |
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

**OStimGTA v5.0.0** — плагин для **GTA VI (Xbox Series `1.0.2.1` под VODKA / Larp / VIctory / Darner)**, добавляющий систему сцен **OStim Standalone** с плавными анимациями, естественными касаниями, живой мимикой, 3D-звуком, раздеванием, настройкой внешности, сохранением актёров, свободной камерой и полным внутриигровым меню.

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
> **Обновление с v1.5.x:** старые лаунчеры больше не поддерживаются — скачайте новый `OStimGTA_v5.0.0.zip` и запустите новый `OStimGTA_Installer.exe`. Нажмите **«Установить / Обновить»**: установщик обновит `OStimGTA.asi` и автоматически рассчитает карту касаний для ваших уже установленных паков **без их удаления и повторного скачивания**.

1. Распакуйте `OStimGTA_v5.0.0.zip` в любую папку и запустите **`OStimGTA_Installer.exe`**.
2. Проверьте папку модов (обычно `%LOCALAPPDATA%\VODKA\mods`) и оставьте галочку **«Установить / обновить OStimGTA.asi»**.
3. Нажмите **«Установить / Обновить»** — установщик поставит плагин и базу OStimNG. Дополнительные паки можно добавить в любое время через импортёр в верхней части окна (по ссылке на GitHub или из `.zip`/`.7z`).
4. Запустите GTA VI.

---

## Changelog

### v5.0.0
- **Facial & Orgasm Overhaul + Auto-Eye Contact:** Reworked climax expressions into a 3-phase physiological arc (Onset Surge → Multi-harmonic Spasm Peak with optional upward eye-roll/ahegao flutter → Release & Melt), added pre-climax edge tension ramp (`78–100%`), post-orgasm `Afterglow` mood (`7.5s`), organic L/R brow/eye/mouth asymmetry, stamina-driven breathing, and automatic partner eye-contact tracking whenever a scene does not specify a fixed gaze target.
- **PPA (Procedural Penis Animations):** Added a real-time 3D spring-damper and relative-gravity shaft solver across all 6 penis segments (`MH_C_PenisBase..Tip`) with smooth arousal-driven erection and afterglow softening, live penetration depth and axial thrust velocity tracking, traveling base-to-tip climax arterial throbs, scrotum cremaster lift, and deep-thrust impact impulses coupled directly into the partner's soft-tissue `body_physics`.
- **Procedural Breathing & Orgasm Body Tremors:** Extended `body_physics` with arousal/stamina-driven chest & belly breathing and full-body climax tremor micro-spasms.
- **Edging Mode, Climax Slow-Motion & Stamina Pacing:** Added optional Edging hold at 96% excitement (with HUD `EDGE` badge), phase-preserving climax slow-motion (`0.56×` at peak without animation jumps), post-orgasm `AFTERGLOW` state, and actor stamina/fatigue pacing.
- **Cinematic Camera Director & First-Person POV (`C`):** Added an OStim-style automatic camera director featuring 6 context-aware shot archetypes, automatic Orgasm Hero Close-Up cuts, front-3/4 face framing, world-only LOS wall collision pullback, and subtle handheld sway — plus First-Person POV attached to any actor's eyes with forward near-plane clearance, horizon-stabilized roll, and bounded mouse-look glance. All new options and the `C` keybind are configurable in-game across all 12 UI languages.
- **UI Overhaul, Cast Presets & Blind Hide-UI Navigation:** Added aspect-correct panel scaling, Compact UI mode, Hide All UI (`H`) with blind scene-transition navigation (`↑/↓` + `Enter`), quick-start Cast Presets at the top of the Start Menu, `Tab` weapon-wheel lock & reticle suppression during scenes, and 1:1 skin-overlay stripping for saved characters.
- **Advanced Body Morphs (37 Channels) & Direct Breast Lift:** Expanded `BODY_MORPH_MENU` to all 36 native body morph controls across 8 groups plus direct bone-level Breast Lift (`±200%`), live mid-scene soft-bone recapture, and persistent morph hold for story characters (Lucia / Jason).
- **VicePeds Compatibility & Installer Pack Directory:** Full compatibility with VicePeds (`F3`) custom characters (carrier-mesh protection, gender toggle persisted in `vicepeds_genders.ini`, 1:1 saving/spawning) and updated Installer reference directory with Nexus Mods link support.

### v5.0.0 (RU)
- **Переработка мимики оргазма и авто-контакт глазами:** кульминация теперь проходит 3 физиологические фазы (нарастание → волнообразные спазмы с опциональным закатыванием глаз → расслабление и 7.5-секундное послевкусие `Afterglow`); добавлены нарастающее предкульминационное напряжение (`78–100%`), естественная асимметрия левой/правой половины лица, дыхание от усталости и автоматический зрительный контакт с партнёром, если в сцене не задан фиксированный взгляд.
- **PPA (Procedural Penis Animations):** добавлен процедурный 3D пружинно-демпферный солвер для всех 6 сегментов (`MH_C_PenisBase..Tip`) с относительной гравитацией, плавной эрекцией от возбуждения и мягким спадом в `Afterglow`, отслеживанием глубины и скорости толчков, бегущей пульсацией во время оргазма, сокращением мошонки и передачей импульсов глубоких толчков в физику мягких тканей партнёра.
- **Процедурное дыхание и судороги тела при оргазме:** физика тела дополнена дыханием груди и живота (зависит от возбуждения и выносливости) и дрожью тела во время кульминации.
- **Эджинг, замедление оргазма и выносливость:** добавлены режим удержания возбуждения на 96% (`EDGE`), плавное замедление анимации на пике оргазма без рывков фазы, состояние `AFTERGLOW` и система выносливости актёров.
- **Кинокамера-режиссёр и вид от 1-го лица (`C`):** добавлена автоматическая кинокамера с 6 типами планов, авто-переключением на крупный план лица при оргазме, обходом стен по LOS-лучам и лёгким дыханием камеры, а также режим вида из глаз любого актёра со стабилизацией горизонта и обзором мышью. Все настройки и клавиша `C` доступны в меню на всех 12 языках.
- **Обновление UI, пресеты состава и слепое переключение в режиме `H`:** добавлено корректное масштабирование панелей и логотипа под соотношение сторон, компактный режим, скрытие всего UI (`H`) с возможностью слепого переключения сцен (`↑/↓` + `Enter`), быстрый выбор пресета состава вверху главного меню, блокировка `Tab` и прицела во время сцен, а также точный 1-в-1 спавн кожных оверлеев сохранённых персонажей.
- **Продвинутые морфы тела (37 каналов) и подъём груди:** расширено меню внешности до всех 36 нативных контролов тела в 8 группах + прямой костный подъём груди (`±200%`), мгновенный перезахват мягких костей в сцене и удержание морфов для Люсии и Джейсона.
- **Совместимость с VicePeds и обновлённый справочник установщика:** полная поддержка кастомных моделей VicePeds (`F3`, защита меша при раздевании, переключение и сохранение пола, спавн 1-в-1) и поддержка ссылок Nexus Mods в справочнике паков установщика.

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
