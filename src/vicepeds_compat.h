// src/vicepeds_compat.h — Compatibility with VicePeds (FrosttysBots/VicePeds) custom imported characters.
//
// How VicePeds characters work in GTA VI (1.0.2.1):
//   1. CustomCharacters.exe injects custom 3D character meshes as a lower-body "carrier" MetaPed
//      garment (pants/trousers/dress) while all other MetaPed slots draw an invisible NOTHING piece.
//      Stripping kLowerCats (auto-undress) or applying vanilla GTA VI anatomy onto a VicePeds ped
//      destroys the entire imported 3D mesh (making standalone peds invisible or reverting replaced
//      Jason/Lucia to vanilla bodies).
//   2. CustomCharacters.exe writes loaded character metadata into:
//        <modsDir>/Custom Characters/loader/list.txt
//        <modsDir>/Custom Characters/loader/places-built.txt
//   3. Standalone .character files created before VicePeds v1.1.0 cloned cs_lance_the_dancer (male
//      template), so IS_PED_MALE returned true even for female characters; list.txt column 5 records
//      the true gender ("female" / "male").
//   4. VicePeds skeletons (csw_*) preserve the exact 560 GTA VI bone names/IDs (SKEL_ROOT, SKEL_Pelvis,
//      SKEL_Spine0..3, SKEL_Head, etc.), so OStimGTA's SkeletonManager animates them natively.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "appearance_config.h"
#include "natives.h"
#include "saved_characters.h"

namespace ostim::vicepeds {

// Verified GTA VI protagonist 64-bit model keys (player_story000_01 / player_story000_00)
constexpr uint64_t kJasonModelKey = 0xFBF1DAE41545B75Dull;
constexpr uint64_t kLuciaModelKey = 0x6B13B6B43F959856ull;

struct CustomCharacter {
    uint64_t    modelKey    = 0;
    float       heightM     = 0.0f;
    std::string displayName;
    std::string fileName;
    std::string pedName;
    std::string source;
    bool        isFemale    = true;
    bool        hasGender   = false;
    bool        adultOk     = true;
};

struct State {
    std::unordered_map<uint64_t, CustomCharacter> byModelKey;
    std::vector<CustomCharacter>                  adultList;
    std::unordered_map<uint64_t, bool>            genderOverrides;  // modelKey -> isFemale (persisted)
    std::string                                   overrideIniPath;
    bool                                          jasonReplaced = false;
    bool                                          luciaReplaced = false;
    std::string                                   jasonName;
    std::string                                   luciaName;
    std::string                                   loaderDir;
};

inline State g_state;

namespace detail {

inline std::string trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

inline std::string toLowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::vector<std::string> splitTabs(const std::string& line) {
    std::vector<std::string> cols;
    size_t start = 0;
    while (true) {
        const size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            cols.push_back(trim(line.substr(start)));
            break;
        }
        cols.push_back(trim(line.substr(start, tab - start)));
        start = tab + 1;
    }
    return cols;
}

inline std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const char last = a.back();
    if (last == '/' || last == '\\') return a + b;
#ifdef OSTIM_PENGVIN
    return a + "/" + b;
#else
    return a + "\\" + b;
#endif
}

inline std::string parentDir(const std::string& p) {
    if (p.empty()) return {};
    size_t end = p.size();
    while (end > 0 && (p[end - 1] == '/' || p[end - 1] == '\\')) --end;
    if (end == 0) return {};
    const size_t sep = p.find_last_of("/\\", end - 1);
    if (sep == std::string::npos) return {};
    return p.substr(0, sep);
}

inline bool fileReadable(const std::string& path) {
    std::ifstream f(path);
    return f.good();
}

inline bool parseHex64(const std::string& raw, uint64_t& out) {
    std::string s = trim(raw);
    if (s.empty()) return false;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s = s.substr(2);
    }
    if (s.empty() || s.size() > 16) return false;
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    char* endPtr = nullptr;
    out = std::strtoull(s.c_str(), &endPtr, 16);
    return (endPtr && *endPtr == '\0' && out != 0);
}

inline bool parseFloatSafe(const std::string& raw, float& out) {
    const std::string s = trim(raw);
    if (s.empty()) return false;
    char* endPtr = nullptr;
    const float v = std::strtof(s.c_str(), &endPtr);
    if (!endPtr || endPtr == s.c_str() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

inline std::string stripExtension(const std::string& fn) {
    const size_t slash = fn.find_last_of("/\\");
    const std::string base = (slash == std::string::npos) ? fn : fn.substr(slash + 1);
    const size_t dot = base.find_last_of('.');
    return (dot == std::string::npos || dot == 0) ? base : base.substr(0, dot);
}

inline bool evaluateAdultSafety(const CustomCharacter& c) {
    if (c.heightM > 0.1f && c.heightM < safety::kMinAdultHeightMeters) {
        return false;
    }
    if (!c.displayName.empty() && !safety::isAdultModelName(c.displayName.c_str())) {
        return false;
    }
    if (!c.fileName.empty() && !safety::isAdultModelName(c.fileName.c_str())) {
        return false;
    }
    if (!c.pedName.empty() && !safety::isAdultModelName(c.pedName.c_str())) {
        return false;
    }
    return true;
}

}  // namespace detail

// Strict 18+ safety hook registered into safety::g_customModelSafetyCheck.
// Returns false if `modelKey` is a known VicePeds custom character that fails adult height/name checks.
inline bool safetyCheckModelKey(uint64_t modelKey, float* outHeight) {
    if (!modelKey) return true;
    const auto it = g_state.byModelKey.find(modelKey);
    if (it == g_state.byModelKey.end()) return true;
    const CustomCharacter& c = it->second;
    if (outHeight && c.heightM > 0.1f) {
        *outHeight = c.heightM;
    }
    return c.adultOk;
}

inline void clear() {
    auto savedOverrides = std::move(g_state.genderOverrides);
    auto savedPath      = std::move(g_state.overrideIniPath);
    g_state = State{};
    g_state.genderOverrides = std::move(savedOverrides);
    g_state.overrideIniPath = std::move(savedPath);
}

inline void applyGenderOverrides() {
    for (const auto& kv : g_state.genderOverrides) {
        auto it = g_state.byModelKey.find(kv.first);
        if (it != g_state.byModelKey.end()) {
            it->second.isFemale  = kv.second;
            it->second.hasGender = true;
        }
        for (auto& c : g_state.adultList) {
            if (c.modelKey == kv.first) {
                c.isFemale  = kv.second;
                c.hasGender = true;
            }
        }
    }
}

inline bool saveGenderOverrides() {
    if (g_state.overrideIniPath.empty()) return false;
    std::ofstream f(g_state.overrideIniPath, std::ios::trunc);
    if (!f.is_open()) return false;
    f << "; OStimGTA VicePeds gender overrides (persists across VicePeds list.txt regeneration)\n";
    f << "; Format: <modelKey_hex>=female|male\n";
    for (const auto& kv : g_state.genderOverrides) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(kv.first));
        f << buf << "=" << (kv.second ? "female" : "male");
        if (const auto it = g_state.byModelKey.find(kv.first); it != g_state.byModelKey.end() && !it->second.displayName.empty()) {
            f << " ; " << it->second.displayName;
        }
        f << "\n";
    }
    return f.good();
}

inline bool loadGenderOverrides(const std::string& path) {
    g_state.overrideIniPath = path;
    g_state.genderOverrides.clear();
    if (path.empty()) return false;
    std::ifstream f(path);
    if (!f.is_open()) return false;
    std::string line;
    while (std::getline(f, line)) {
        const size_t semi = line.find(';');
        if (semi != std::string::npos) line.erase(semi);
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        const std::string s = detail::trim(line);
        if (s.empty()) continue;
        const size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        uint64_t mk = 0;
        if (!detail::parseHex64(s.substr(0, eq), mk)) continue;
        const std::string val = detail::toLowerCopy(detail::trim(s.substr(eq + 1)));
        if (val == "female" || val == "f" || val == "1" || val == "true") {
            g_state.genderOverrides[mk] = true;
        } else if (val == "male" || val == "m" || val == "0" || val == "false") {
            g_state.genderOverrides[mk] = false;
        }
    }
    applyGenderOverrides();
    return true;
}

inline bool setGenderOverride(uint64_t modelKey, bool isFemale) {
    if (!modelKey) return false;
    g_state.genderOverrides[modelKey] = isFemale;
    applyGenderOverrides();
    return saveGenderOverrides();
}

inline bool toggleGenderForModelKey(uint64_t modelKey, bool currentIsFemale) {
    const bool newIsFemale = !currentIsFemale;
    setGenderOverride(modelKey, newIsFemale);
    return newIsFemale;
}

// Loads VicePeds metadata directly from `<loaderDir>/list.txt` and `<loaderDir>/places-built.txt`.
inline bool reloadFromLoaderDir(const std::string& loaderDir) {
    clear();
    safety::g_customModelSafetyCheck = &safetyCheckModelKey;
    if (loaderDir.empty()) return false;

    const std::string listPath   = detail::joinPath(loaderDir, "list.txt");
    const std::string placesPath = detail::joinPath(loaderDir, "places-built.txt");
    const bool hasList   = detail::fileReadable(listPath);
    const bool hasPlaces = detail::fileReadable(placesPath);
    if (!hasList && !hasPlaces) return false;

    g_state.loaderDir = loaderDir;

    // Map lowercased filename -> displayName so places-built.txt can show friendly names
    std::unordered_map<std::string, std::string> fileToDisplayName;

    if (hasList) {
        std::ifstream f(listPath);
        std::string line;
        while (std::getline(f, line)) {
            const std::string trimmed = detail::trim(line);
            if (trimmed.empty()) continue;
            // CustomCharacters.exe writes error entries prefixed with "!\t..."
            if (trimmed[0] == '!' || trimmed[0] == '#') continue;

            const auto cols = detail::splitTabs(trimmed);
            if (cols.size() < 3) continue;

            CustomCharacter c{};
            if (!detail::parseHex64(cols[0], c.modelKey)) continue;
            detail::parseFloatSafe(cols[1], c.heightM);
            c.displayName = cols[2];
            if (cols.size() >= 4) c.fileName = cols[3];
            if (cols.size() >= 5) {
                const std::string g = detail::toLowerCopy(cols[4]);
                if (g == "female" || g == "f") {
                    c.isFemale  = true;
                    c.hasGender = true;
                } else if (g == "male" || g == "m") {
                    c.isFemale  = false;
                    c.hasGender = true;
                }
            }
            if (cols.size() >= 6) c.pedName = cols[5];
            if (cols.size() >= 7) c.source  = cols[6];

            if (c.displayName.empty()) {
                c.displayName = !c.fileName.empty() ? detail::stripExtension(c.fileName)
                              : (!c.pedName.empty() ? c.pedName : "Custom Character");
            }

            c.adultOk = detail::evaluateAdultSafety(c);

            if (!c.fileName.empty()) {
                fileToDisplayName[detail::toLowerCopy(c.fileName)] = c.displayName;
                fileToDisplayName[detail::toLowerCopy(detail::stripExtension(c.fileName))] = c.displayName;
            }

            g_state.byModelKey[c.modelKey] = c;
            if (c.adultOk) {
                g_state.adultList.push_back(c);
            }
        }
    }

    if (hasPlaces) {
        std::ifstream f(placesPath);
        std::string line;
        while (std::getline(f, line)) {
            const std::string trimmed = detail::trim(line);
            if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == '!') continue;
            const auto cols = detail::splitTabs(trimmed);
            if (cols.size() < 2) continue;

            const std::string slot = detail::toLowerCopy(cols[0]);
            const std::string val  = cols[1];
            const std::string valLow = detail::toLowerCopy(val);
            const bool active = !val.empty() && valLow != "none" && valLow != "default" && valLow != "vanilla";

            auto resolveFriendly = [&]() -> std::string {
                if (!active) return {};
                auto it = fileToDisplayName.find(valLow);
                if (it != fileToDisplayName.end()) return it->second;
                const std::string stem = detail::stripExtension(val);
                auto it2 = fileToDisplayName.find(detail::toLowerCopy(stem));
                if (it2 != fileToDisplayName.end()) return it2->second;
                return stem;
            };

            if (slot == "jason") {
                g_state.jasonReplaced = active;
                g_state.jasonName     = resolveFriendly();
            } else if (slot == "lucia") {
                g_state.luciaReplaced = active;
                g_state.luciaName     = resolveFriendly();
            }
        }
    }

    applyGenderOverrides();
    return true;
}

// Auto-discovers `<modsDir>/Custom Characters/loader` across Windows (ViceHook) and PengVIn layouts.
inline bool reload(const std::string& dllDir, const std::string& gameDir = {}) {
    clear();
    safety::g_customModelSafetyCheck = &safetyCheckModelKey;

    std::vector<std::string> candidates;
    auto pushModsRoot = [&](const std::string& root) {
        if (root.empty()) return;
        const std::string cc = detail::joinPath(detail::joinPath(root, "Custom Characters"), "loader");
        if (std::find(candidates.begin(), candidates.end(), cc) == candidates.end()) {
            candidates.push_back(cc);
        }
    };

    pushModsRoot(dllDir);
    const std::string parent = detail::parentDir(dllDir);
    pushModsRoot(parent);
    if (!gameDir.empty()) {
        pushModsRoot(detail::joinPath(gameDir, "mods"));
        pushModsRoot(detail::joinPath(gameDir, "plugins"));
    }

    for (const std::string& dir : candidates) {
        if (reloadFromLoaderDir(dir)) {
            return true;
        }
    }
    return false;
}

inline const CustomCharacter* findByModelKey(uint64_t modelKey) {
    if (!modelKey) return nullptr;
    const auto it = g_state.byModelKey.find(modelKey);
    return (it != g_state.byModelKey.end()) ? &it->second : nullptr;
}

inline bool jasonReplaced() { return g_state.jasonReplaced; }
inline bool luciaReplaced() { return g_state.luciaReplaced; }

// True if `modelKey` belongs to a VicePeds custom character (either a standalone .character
// or a protagonist slot replaced in places-built.txt). Such models carry their entire 3D mesh
// inside a lower-body MetaPed garment and MUST NOT be stripped by undressPed().
inline bool isCustomModel(uint64_t modelKey) {
    if (!modelKey) return false;
    if (g_state.byModelKey.find(modelKey) != g_state.byModelKey.end()) return true;
    if (g_state.jasonReplaced && modelKey == kJasonModelKey) return true;
    if (g_state.luciaReplaced && modelKey == kLuciaModelKey) return true;
    return false;
}

inline bool isCustomPed(Ped ped) {
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    return isCustomModel(nat::getEntityModel(ped));
}

// Gender detection that respects persisted OStimGTA gender overrides first, then VicePeds
// list.txt metadata (fixes female .character files built on male cs_lance_the_dancer templates).
inline bool isPedFemaleSmart(Ped ped) {
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    const uint64_t mk = nat::getEntityModel(ped);
    if (mk) {
        if (const auto ov = g_state.genderOverrides.find(mk); ov != g_state.genderOverrides.end()) {
            return ov->second;
        }
    }
    if (const CustomCharacter* c = findByModelKey(mk)) {
        if (c->hasGender) return c->isFemale;
    }
    return !nat::isPedMale(ped);
}

inline std::string displayNameForModelKey(uint64_t modelKey) {
    if (const CustomCharacter* c = findByModelKey(modelKey)) {
        return c->displayName;
    }
    if (g_state.jasonReplaced && modelKey == kJasonModelKey && !g_state.jasonName.empty()) {
        return g_state.jasonName;
    }
    if (g_state.luciaReplaced && modelKey == kLuciaModelKey && !g_state.luciaName.empty()) {
        return g_state.luciaName;
    }
    return {};
}

inline std::string displayNameForPed(Ped ped) {
    if (!ped.valid() || !nat::doesEntityExist(ped)) return {};
    return displayNameForModelKey(nat::getEntityModel(ped));
}

inline const std::vector<CustomCharacter>& adultCharacters() {
    return g_state.adultList;
}

inline size_t totalLoadedCount() {
    return g_state.byModelKey.size();
}

// Converts a VicePeds CustomCharacter into a virtual SavedCharacter entry for seamless
// spawning via spawnSavedCharacter1to1() in Actors Menu (Replace / Add to Scene).
inline SavedCharacter makeSavedCharacter(const CustomCharacter& c,
                                         const FemaleAppearance& defFem,
                                         const MaleAppearance& defMale) {
    SavedCharacter sc{};
    sc.name      = c.displayName;
    sc.modelKey  = c.modelKey;
    sc.isFemale  = c.hasGender ? c.isFemale : true;
    sc.keyGender = sc.isFemale ? 1u : 0u;
    sc.lookIdx   = -1;  // Skip MetaPed Look override — keep VicePeds carrier outfit intact
    sc.femaleApp = defFem;
    sc.femaleApp.clamp();
    sc.maleApp   = defMale;
    sc.maleApp.clamp();
    return sc;
}

}  // namespace ostim::vicepeds
