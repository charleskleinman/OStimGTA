# Contributing to OStimGTA

Thank you for your interest in contributing to **OStimGTA**!  
This document explains how to build the project, what kinds of contributions are welcome, and how to submit a Pull Request.

---

## Scope & Content Policy

Before contributing, please keep these project rules in mind:

1. **Strict 18+ Adult-Only Scope:** Minors, animals, and dead NPCs must remain excluded from all scenes and code paths. Any change weakening or bypassing these safeguards will be rejected.
2. **Clean Repository (No Bundled Packs):** Do **not** commit third-party OStim Standalone animation packs, `.hkx` / `.oanim` pack archives, copyrighted game assets, or compiled binaries (`*.asi`, `*.exe`, `*.obj`, `*.so`) to the repository.
3. **SFW Repository Policy:** Keep all issues, Pull Requests, commit messages, comments, and documentation **Safe For Work (SFW)** in accordance with GitHub's Acceptable Use Policies. Do not upload explicit screenshots or videos to Issues or PRs.
4. **License:** All contributions are licensed under the **GNU General Public License v3.0** ([LICENSE](LICENSE)). Do not submit code copied from proprietary or GPL-incompatible projects.

---

## What Contributions Are Welcome

- **Bug fixes** in the C++ plugin (`src/`), Linux PengVIn host (`pengvin/`), or Python installer/converter tools (`tools/`).
- **UI Translations & Localization Fixes** in `src/i18n.h` (UTF-8, covering the 12 supported languages or adding new ones).
- **Compatibility improvements** for **ViceHook**, **VISE**, **PengVIn**, and sibling mods (`Kerosene.asi`, `BodyDetails.asi`, `VISF`, etc.).
- **Documentation improvements** in `README.md` or comments.
- **Unit tests** in `tests/`.

For large architectural changes or new features, please open a **Feature Request** issue first to discuss the design before spending time on implementation.

---

## Building From Source

### Windows (`OStimGTA.asi` — ViceHook / VISE)

**Prerequisites:**
- Windows x64
- Visual Studio 2022 (with **Desktop development with C++** / MSVC v143, C++20)

**Build:**
```bat
build.bat
```

This builds `sdk\ViceHook.lib` and compiles `src\OStimGTA.cpp` into `OStimGTA.asi` (`/std:c++20 /O2 /MT /utf-8 /W4`).

### Linux (`libostimgta.so` — PengVIn)

**Prerequisites:**
- x86_64 Linux
- `g++` (GCC 11+ with C++20 support)

**Build:**
```bash
./build_pengvin.sh
```

Output is placed in `dist/pengvin/ostimgta/libostimgta.so`.

### Python Tools & Tests

Python tools (`tools/`) and test scripts (`tests/`) require **Python 3.10+**.  
If you modify converter, contact-baking, or scene logic, please run the relevant tests in `tests/` before submitting your PR.

---

## Submitting a Pull Request

1. Fork the repository and create a topic branch from `main` (e.g., `fix/freecam-fov` or `i18n/de-fixes`).
2. Keep changes focused — one logical fix or feature per PR.
3. Match the existing code style:
   - UTF-8 encoding (especially important in `src/i18n.h`).
   - Avoid introducing compiler warnings under MSVC `/W4` or GCC `-Wall`.
   - Do not commit build artifacts, backup folders, or local `.ini` / log files.
4. Test your changes in-game (on ViceHook and/or VISE, or PengVIn for Linux changes) and run applicable unit tests.
5. Open a Pull Request against `main` and fill out the Pull Request template completely.

---

## Reporting Bugs & Requesting Features

- Use the **Bug Report** or **Feature Request** issue templates when opening an issue.
- Include your OStimGTA version, mod loader (**ViceHook** / **VISE** / **PengVIn**), runner (**VODKA / Larp / VIctory / Darner**), and relevant log excerpts (`ViceHook.log` or `vise.log`).
- For general installation questions or gameplay help, see [SUPPORT.md](SUPPORT.md).
