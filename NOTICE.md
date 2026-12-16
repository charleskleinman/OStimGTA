# Third-Party Licenses & Credits

**OStimGTA** is licensed under the **GNU General Public License v3.0** (see [LICENSE](LICENSE)).

This project builds upon, interfaces with, or references the following third-party works and community projects. Each retains its own license and copyright.

---

## 1. ViceHook (MIT License)

OStimGTA is a native C++20 plugin built against the **ViceHook** SDK ([https://github.com/0x000NULL/vicehook](https://github.com/0x000NULL/vicehook)).

```text
MIT License

Copyright (c) 2026 Ethan Aldrich

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Per ViceHook's `NOTICE.md`, ViceHook's runtime and SDK incorporate:
- **GTA VI NativeDB** from ScriptHook VI (`modpapi/scripthook-vi`), licensed under **CC BY 4.0**.
- **MinHook** v1.3.3 (Copyright (C) 2009-2017 Tsuda Kageyu) with **Hacker Disassembler Engine** (Copyright (c) 2008-2009 Vyacheslav Patkov), licensed under **BSD 2-Clause**.
- **Lua 5.4.7** (Copyright (C) 1994-2024 Lua.org, PUC-Rio), licensed under the **MIT License**.

---

## 2. GTA VI NativeDB (CC BY 4.0)

Native function names, hashes, and signatures used in `src/natives.h` and via the ViceHook SDK are derived from the **GTA VI NativeDB** ([https://github.com/modpapi/scripthook-vi](https://github.com/modpapi/scripthook-vi)), licensed under **Creative Commons Attribution 4.0 International (CC BY 4.0)** ([https://creativecommons.org/licenses/by/4.0/](https://creativecommons.org/licenses/by/4.0/)).

No source code from ScriptHook VI is included in OStimGTA. The CC BY 4.0 license applies only to the NativeDB database itself and grants no rights over GTA VI or Rockstar Games / Take-Two Interactive material.

---

## 3. Kerosene (MIT License)

**Kerosene** ([https://github.com/ACDevkit/Kerosene](https://github.com/ACDevkit/Kerosene)) was used as a technical reference for GTA VI FreeCam rotation units (`SET_CAM_ROT` radian convention).

```text
MIT License

Copyright (c) 2026 ACDevkit and the Kerosene contributors (https://github.com/ACDevkit/Kerosene, https://kerosene.gg)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 4. OStim Standalone / OStimNG (GNU GPL v3.0)

OStimGTA implements the **OStim Standalone (OStimNG)** scene graph, action/alignment format, and animation ecosystem ([https://github.com/VersuchDrei/OStimNG](https://github.com/VersuchDrei/OStimNG)), licensed under the **GNU General Public License v3.0**.

**OStim Standalone / OStimNG Authors & Contributors:**
- VersuchDrei
- Sairion350
- Qudix
- Ace
- Moon
- Gus Crow
- Keed

---

## 5. Third-Party Animation Packs (Not Bundled)

**No third-party animation files (`.hkx`, `.oanim`), audio packs, or scene packs are redistributed in the OStimGTA release archive.**

Instead, `OStimGTA_Installer.exe` downloads user-selected packs directly from their original official GitHub repositories (or imports user-supplied archives locally) and converts them locally on the user's machine. Full credit belongs to the original animators, pack maintainers, and OStim Standalone porters:

| Pack | Original Author(s) | OStim SA Port / Source |
|---|---|---|
| **OStimNG Base** | OStim Team (VersuchDrei, Sairion350, Qudix, Ace, Moon, Gus Crow, Keed) | `VersuchDrei/OStimNG` |
| **OARE (Open Animations Romance & Erotica)** | `acepleiades`, Frolique | `acepleiades/OARE-for-OStim-SA` |
| **Lovemaking Compendium** | Moon (`MoonTheAtticLover`) | `MoonTheAtticLover/Lovemaking-Compendium-for-OStim-Standalone` |
| **Billyy's Animations** | Billyy | `tetherball88/billyys-port-to-ostim-sa` |
| **Anub's Animations** | Anub | `tetherball88/anubs-port-to-ostim-sa` |
| **Leito's Animations** | Leito | `tetherball88/leitos-port-to-ostim-sa` |
| **Nibbles' Animations** | SirNibbles | `tetherball88/nibbles-port-to-ostim-sa` |
| **NCK30's Animations** | NCK30 | `tetherball88/NCK30-s-Animations-for-Ostim-Standalone` |
| **OSex (Vanilla + Attire + DualWield)** | CEO (`legendofceo`) | `tetherball88/OStim-OSA-animations-port` |
| **OStim Community Resource** | `acepleiades` & contributors | `acepleiades/OStim-Community-Resource` |
| **Assorted Pack Patches & Ports** | — | `tetherball88`, `Magink666` |

---

## Disclaimer

OStimGTA contains no Rockstar Games / Take-Two Interactive code, data, or assets. Grand Theft Auto VI is a trademark of Take-Two Interactive Software, Inc. This project is an independent, non-commercial community modification and is not affiliated with Rockstar Games, Take-Two Interactive, the VODKA / Larp / VIctory / Darner authors, or the ViceHook authors.
