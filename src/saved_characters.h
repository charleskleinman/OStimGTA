// src/saved_characters.h — 1:1 saved character persistence (MetaPed Look, full outfit pieces,
// CrExpressions body/face morphs, and anatomy appearance settings).
// Header-only, zero external dependencies, zero TLS / thread_local.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "appearance_config.h"

namespace ostim {

struct SavedCharacterPiece {
    uint32_t item   = 0;
    uint32_t cat    = 0;
    uint64_t keyLo  = 0;
    uint32_t keyHi  = 0;
    bool     hasKey = false;
};

struct SavedCharacterExpr {
    uint32_t hash = 0;
    float    val  = 0.0f;
};

struct SavedCharacter {
    std::string                      name;
    bool                             isFemale  = true;
    bool                             isPlayer  = false;
    uint64_t                         modelKey  = 0;
    int                              lookIdx   = -1;
    uint32_t                         lookId    = 0;
    uint32_t                         filedHash = 0;
    uint32_t                         keyGender = 0;
    std::vector<SavedCharacterPiece> pieces;
    std::vector<SavedCharacterExpr>  exprs;
    FemaleAppearance                 femaleApp{};
    MaleAppearance                   maleApp{};
};

struct SceneCastPreset {
    std::string                 name;
    std::vector<SavedCharacter> actors;
};

class SavedCharacterStore {
public:
    SavedCharacterStore() = default;

    size_t count() const { return entries_.size(); }
    const std::vector<SavedCharacter>& entries() const { return entries_; }
    const std::string& filePath() const { return filePath_; }

    const SavedCharacter* get(size_t idx) const {
        return (idx < entries_.size()) ? &entries_[idx] : nullptr;
    }

    bool load(const std::string& path) {
        filePath_ = path;
        entries_.clear();
        if (path.empty()) return false;

        std::ifstream f(path);
        if (!f.is_open()) return false;

        bool hasSection = false;
        SavedCharacter cur{};

        auto flushCur = [&]() {
            if (!hasSection) return;
            if (cur.modelKey != 0) {
                cur.femaleApp.clamp();
                cur.maleApp.clamp();
                cur.name = sanitizeName(cur.name);
                if (cur.name.empty()) {
                    cur.name = nextAutoName(cur.isFemale);
                }
                entries_.push_back(std::move(cur));
            }
            cur        = SavedCharacter{};
            hasSection = false;
        };

        std::string line;
        bool firstLine = true;
        while (std::getline(f, line)) {
            if (firstLine) {
                firstLine = false;
                if (line.size() >= 3 &&
                    static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB &&
                    static_cast<unsigned char>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }
            }
            const std::string s = trim(line);
            if (s.empty() || s[0] == ';' || s[0] == '#') continue;

            if (s.front() == '[' && s.back() == ']') {
                flushCur();
                cur        = SavedCharacter{};
                hasSection = true;
                continue;
            }
            if (!hasSection) continue;

            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = toUpperAscii(trim(s.substr(0, eq)));
            const std::string val = trim(s.substr(eq + 1));

            if      (key == "NAME")              cur.name                  = sanitizeName(val);
            else if (key == "ISFEMALE")          cur.isFemale              = parseBool(val, cur.isFemale);
            else if (key == "ISPLAYER")          cur.isPlayer              = parseBool(val, cur.isPlayer);
            else if (key == "MODELKEY")          cur.modelKey              = parseHex64(val, cur.modelKey);
            else if (key == "LOOKIDX")           cur.lookIdx               = parseInt(val, cur.lookIdx, -1, 1024);
            else if (key == "LOOKID")            cur.lookId                = parseHex32(val, cur.lookId);
            else if (key == "FILEDHASH")         cur.filedHash             = parseHex32(val, cur.filedHash);
            else if (key == "KEYGENDER")         cur.keyGender             = static_cast<uint32_t>(parseInt(val, static_cast<int>(cur.keyGender), 0, 1));
            else if (key == "PIECES")            parsePieces(val, cur.pieces);
            else if (key == "EXPRS")             parseExprs(val, cur.exprs);
            else if (key == "FEMALENIPPLES")     cur.femaleApp.nipples     = parseBool(val, cur.femaleApp.nipples);
            else if (key == "FEMALEAREOLASTYLE") cur.femaleApp.areolaStyle = parseInt(val, cur.femaleApp.areolaStyle, -1, 5);
            else if (key == "FEMALEGENITALS")    cur.femaleApp.genitals    = parseBool(val, cur.femaleApp.genitals);
            else if (key == "FEMALEGENITALPACK") cur.femaleApp.genitalPack = parseInt(val, cur.femaleApp.genitalPack, -1, 2);
            else if (key == "FEMALEPUBICSTYLE")  cur.femaleApp.pubicStyle  = parseInt(val, cur.femaleApp.pubicStyle, -1, 3);
            else if (key == "MALEGENITALS")      cur.maleApp.genitals      = parseBool(val, cur.maleApp.genitals);
            else if (key == "MALEPUBICSTYLE")    cur.maleApp.pubicStyle    = parseInt(val, cur.maleApp.pubicStyle, -1, 2);
        }
        flushCur();
        return true;
    }

    bool save(const std::string& path = {}) const {
        const std::string outPath = path.empty() ? filePath_ : path;
        if (outPath.empty()) return false;

        std::ofstream f(outPath, std::ios::trunc);
        if (!f.is_open()) return false;

        auto bstr = [](bool v) { return v ? "true" : "false"; };
        f << "; OStimGTA saved 1:1 characters (UTF-8)\n\n";

        char hexBuf[64];
        for (size_t i = 0; i < entries_.size(); ++i) {
            const SavedCharacter& sc = entries_[i];
            FemaleAppearance fem = sc.femaleApp;
            MaleAppearance   mal = sc.maleApp;
            fem.clamp();
            mal.clamp();

            f << "[Character." << i << "]\n";
            f << "name=" << sanitizeName(sc.name) << "\n";
            f << "isFemale=" << bstr(sc.isFemale) << "\n";

            std::snprintf(hexBuf, sizeof(hexBuf), "0x%016llX",
                          static_cast<unsigned long long>(sc.modelKey));
            f << "modelKey=" << hexBuf << "\n";
            f << "lookIdx=" << sc.lookIdx << "\n";

            std::snprintf(hexBuf, sizeof(hexBuf), "0x%08X", sc.lookId);
            f << "lookId=" << hexBuf << "\n";

            std::snprintf(hexBuf, sizeof(hexBuf), "0x%08X", sc.filedHash);
            f << "filedHash=" << hexBuf << "\n";
            f << "keyGender=" << sc.keyGender << "\n";

            f << "pieces=";
            for (size_t pi = 0; pi < sc.pieces.size(); ++pi) {
                const auto& p = sc.pieces[pi];
                if (pi > 0) f << ",";
                std::snprintf(hexBuf, sizeof(hexBuf), "%08X:%08X:%016llX:%08X:%d",
                              p.item,
                              p.cat,
                              static_cast<unsigned long long>(p.keyLo),
                              p.keyHi,
                              p.hasKey ? 1 : 0);
                f << hexBuf;
            }
            f << "\n";

            f << "exprs=";
            bool firstExpr = true;
            for (const auto& e : sc.exprs) {
                if (!e.hash || !std::isfinite(e.val)) continue;
                if (!firstExpr) f << ",";
                firstExpr = false;
                std::snprintf(hexBuf, sizeof(hexBuf), "%08X=%.5g", e.hash, e.val);
                f << hexBuf;
            }
            f << "\n";

            f << "femaleNipples="     << bstr(fem.nipples)  << "\n";
            f << "femaleAreolaStyle=" << fem.areolaStyle    << "\n";
            f << "femaleGenitals="    << bstr(fem.genitals) << "\n";
            f << "femaleGenitalPack=" << fem.genitalPack    << "\n";
            f << "femalePubicStyle="  << fem.pubicStyle     << "\n";
            f << "maleGenitals="      << bstr(mal.genitals) << "\n";
            f << "malePubicStyle="    << mal.pubicStyle     << "\n\n";
        }
        return f.good();
    }

    int add(SavedCharacter sc) {
        sc.name = sanitizeName(sc.name);
        if (sc.name.empty()) {
            sc.name = nextAutoName(sc.isFemale);
        }
        sc.femaleApp.clamp();
        sc.maleApp.clamp();
        entries_.push_back(std::move(sc));
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return static_cast<int>(entries_.size()) - 1;
    }

    bool rename(size_t idx, const std::string& newName) {
        if (idx >= entries_.size()) return false;
        const std::string clean = sanitizeName(newName);
        if (clean.empty()) return false;
        entries_[idx].name = clean;
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return true;
    }

    bool toggleGender(size_t idx, bool* outNewIsFemale = nullptr) {
        if (idx >= entries_.size()) return false;
        entries_[idx].isFemale  = !entries_[idx].isFemale;
        entries_[idx].keyGender = entries_[idx].isFemale ? 1u : 0u;
        if (outNewIsFemale) *outNewIsFemale = entries_[idx].isFemale;
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return true;
    }

    bool remove(size_t idx) {
        if (idx >= entries_.size()) return false;
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(idx));
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return true;
    }

private:
    std::vector<SavedCharacter> entries_;
    std::string                 filePath_;

    std::string nextAutoName(bool isFemale) const {
        const char* prefix = isFemale ? "Female #" : "Male #";
        for (int n = 1; n < 10000; ++n) {
            const std::string cand = std::string(prefix) + std::to_string(n);
            bool taken = false;
            for (const auto& e : entries_) {
                if (e.name == cand) {
                    taken = true;
                    break;
                }
            }
            if (!taken) return cand;
        }
        return isFemale ? "Female" : "Male";
    }

    static std::string trim(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    static std::string sanitizeName(std::string s) {
        for (char& c : s) {
            if (c == '\r' || c == '\n') c = ' ';
        }
        return trim(s);
    }

    static std::string toUpperAscii(std::string s) {
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    }

    static bool parseBool(const std::string& val, bool fallback) {
        const std::string u = toUpperAscii(trim(val));
        if (u == "1" || u == "TRUE" || u == "YES" || u == "ON") return true;
        if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
        return fallback;
    }

    static int parseInt(const std::string& val, int fallback, int lo, int hi) {
        const std::string t = trim(val);
        if (t.empty()) return fallback;
        char* end = nullptr;
        const long v = std::strtol(t.c_str(), &end, 10);
        if (end == t.c_str()) return fallback;
        return std::clamp(static_cast<int>(v), lo, hi);
    }

    static uint32_t parseHex32(const std::string& val, uint32_t fallback) {
        const std::string t = trim(val);
        if (t.empty()) return fallback;
        char* end = nullptr;
        const unsigned long v = std::strtoul(t.c_str(), &end, 16);
        if (end == t.c_str()) return fallback;
        return static_cast<uint32_t>(v);
    }

    static uint64_t parseHex64(const std::string& val, uint64_t fallback) {
        const std::string t = trim(val);
        if (t.empty()) return fallback;
        char* end = nullptr;
        const unsigned long long v = std::strtoull(t.c_str(), &end, 16);
        if (end == t.c_str()) return fallback;
        return static_cast<uint64_t>(v);
    }

    static void parsePieces(const std::string& val, std::vector<SavedCharacterPiece>& out) {
        out.clear();
        if (val.empty()) return;
        std::istringstream ss(val);
        std::string tok;
        while (std::getline(ss, tok, ',')) {
            const std::string t = trim(tok);
            if (t.empty()) continue;

            std::string parts[5];
            int nParts = 0;
            size_t start = 0;
            while (nParts < 5) {
                const size_t colon = t.find(':', start);
                if (colon == std::string::npos) {
                    parts[nParts++] = trim(t.substr(start));
                    break;
                }
                parts[nParts++] = trim(t.substr(start, colon - start));
                start = colon + 1;
            }
            if (nParts < 2) continue;

            SavedCharacterPiece p{};
            p.item = parseHex32(parts[0], 0u);
            p.cat  = parseHex32(parts[1], 0u);
            if (!p.item) continue;
            if (nParts >= 3) p.keyLo  = parseHex64(parts[2], 0ull);
            if (nParts >= 4) p.keyHi  = parseHex32(parts[3], 0u);
            if (nParts >= 5) p.hasKey = parseBool(parts[4], (p.keyLo != 0 && p.keyHi != 0));
            else             p.hasKey = (p.keyLo != 0 && p.keyHi != 0);
            out.push_back(p);
        }
    }

    static void parseExprs(const std::string& val, std::vector<SavedCharacterExpr>& out) {
        out.clear();
        if (val.empty()) return;
        std::istringstream ss(val);
        std::string tok;
        while (std::getline(ss, tok, ',')) {
            const std::string t = trim(tok);
            if (t.empty()) continue;
            const size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            const uint32_t h = parseHex32(t.substr(0, eq), 0u);
            if (!h) continue;
            const std::string vStr = trim(t.substr(eq + 1));
            if (vStr.empty()) continue;
            char* end = nullptr;
            const float v = std::strtof(vStr.c_str(), &end);
            if (end == vStr.c_str() || !std::isfinite(v)) continue;
            out.push_back(SavedCharacterExpr{h, v});
        }
    }

    friend class SceneCastPresetStore;
};

// ============================================================================
//  SceneCastPresetStore — Saved multi-actor cast presets (self-contained 1:1)
// ============================================================================
class SceneCastPresetStore {
public:
    SceneCastPresetStore() = default;

    size_t count() const { return presets_.size(); }
    const std::vector<SceneCastPreset>& presets() const { return presets_; }
    const std::string& filePath() const { return filePath_; }

    const SceneCastPreset* get(size_t idx) const {
        return (idx < presets_.size()) ? &presets_[idx] : nullptr;
    }

    bool load(const std::string& path) {
        filePath_ = path;
        presets_.clear();
        if (path.empty()) return false;

        std::ifstream f(path);
        if (!f.is_open()) return false;

        enum class SecKind { None, Preset, Actor };
        SecKind secKind = SecKind::None;
        SceneCastPreset curPreset{};
        bool hasPreset = false;
        SavedCharacter curActor{};
        bool hasActor = false;

        auto flushActor = [&]() {
            if (!hasActor) return;
            if (curActor.modelKey != 0 || curActor.isPlayer) {
                curActor.femaleApp.clamp();
                curActor.maleApp.clamp();
                curActor.name = SavedCharacterStore::sanitizeName(curActor.name);
                if (curActor.name.empty()) {
                    curActor.name = curActor.isFemale ? "Female" : "Male";
                }
                curPreset.actors.push_back(std::move(curActor));
            }
            curActor = SavedCharacter{};
            hasActor = false;
        };

        auto flushPreset = [&]() {
            flushActor();
            if (!hasPreset) return;
            if (!curPreset.actors.empty()) {
                curPreset.name = SavedCharacterStore::sanitizeName(curPreset.name);
                if (curPreset.name.empty()) {
                    curPreset.name = nextAutoName(static_cast<int>(curPreset.actors.size()));
                }
                presets_.push_back(std::move(curPreset));
            }
            curPreset = SceneCastPreset{};
            hasPreset = false;
        };

        std::string line;
        bool firstLine = true;
        while (std::getline(f, line)) {
            if (firstLine) {
                firstLine = false;
                if (line.size() >= 3 &&
                    static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB &&
                    static_cast<unsigned char>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }
            }
            const std::string s = SavedCharacterStore::trim(line);
            if (s.empty() || s[0] == ';' || s[0] == '#') continue;

            if (s.front() == '[' && s.back() == ']') {
                const std::string hdr = SavedCharacterStore::toUpperAscii(
                    SavedCharacterStore::trim(s.substr(1, s.size() - 2)));
                if (hdr.find(".ACTOR.") != std::string::npos) {
                    flushActor();
                    curActor = SavedCharacter{};
                    hasActor = hasPreset;
                    secKind  = hasPreset ? SecKind::Actor : SecKind::None;
                } else if (hdr.rfind("PRESET.", 0) == 0) {
                    flushPreset();
                    curPreset = SceneCastPreset{};
                    hasPreset = true;
                    secKind   = SecKind::Preset;
                } else {
                    flushActor();
                    secKind = SecKind::None;
                }
                continue;
            }
            if (secKind == SecKind::None) continue;

            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = SavedCharacterStore::toUpperAscii(SavedCharacterStore::trim(s.substr(0, eq)));
            const std::string val = SavedCharacterStore::trim(s.substr(eq + 1));

            if (secKind == SecKind::Preset) {
                if (key == "NAME") curPreset.name = SavedCharacterStore::sanitizeName(val);
            } else if (secKind == SecKind::Actor) {
                if      (key == "NAME")              curActor.name                  = SavedCharacterStore::sanitizeName(val);
                else if (key == "ISFEMALE")          curActor.isFemale              = SavedCharacterStore::parseBool(val, curActor.isFemale);
                else if (key == "ISPLAYER")          curActor.isPlayer              = SavedCharacterStore::parseBool(val, curActor.isPlayer);
                else if (key == "MODELKEY")          curActor.modelKey              = SavedCharacterStore::parseHex64(val, curActor.modelKey);
                else if (key == "LOOKIDX")           curActor.lookIdx               = SavedCharacterStore::parseInt(val, curActor.lookIdx, -1, 1024);
                else if (key == "LOOKID")            curActor.lookId                = SavedCharacterStore::parseHex32(val, curActor.lookId);
                else if (key == "FILEDHASH")         curActor.filedHash             = SavedCharacterStore::parseHex32(val, curActor.filedHash);
                else if (key == "KEYGENDER")         curActor.keyGender             = static_cast<uint32_t>(SavedCharacterStore::parseInt(val, static_cast<int>(curActor.keyGender), 0, 1));
                else if (key == "PIECES")            SavedCharacterStore::parsePieces(val, curActor.pieces);
                else if (key == "EXPRS")             SavedCharacterStore::parseExprs(val, curActor.exprs);
                else if (key == "FEMALENIPPLES")     curActor.femaleApp.nipples     = SavedCharacterStore::parseBool(val, curActor.femaleApp.nipples);
                else if (key == "FEMALEAREOLASTYLE") curActor.femaleApp.areolaStyle = SavedCharacterStore::parseInt(val, curActor.femaleApp.areolaStyle, -1, 5);
                else if (key == "FEMALEGENITALS")    curActor.femaleApp.genitals    = SavedCharacterStore::parseBool(val, curActor.femaleApp.genitals);
                else if (key == "FEMALEGENITALPACK") curActor.femaleApp.genitalPack = SavedCharacterStore::parseInt(val, curActor.femaleApp.genitalPack, -1, 2);
                else if (key == "FEMALEPUBICSTYLE")  curActor.femaleApp.pubicStyle  = SavedCharacterStore::parseInt(val, curActor.femaleApp.pubicStyle, -1, 3);
                else if (key == "MALEGENITALS")      curActor.maleApp.genitals      = SavedCharacterStore::parseBool(val, curActor.maleApp.genitals);
                else if (key == "MALEPUBICSTYLE")    curActor.maleApp.pubicStyle    = SavedCharacterStore::parseInt(val, curActor.maleApp.pubicStyle, -1, 2);
            }
        }
        flushPreset();
        return true;
    }

    bool save(const std::string& path = {}) const {
        const std::string outPath = path.empty() ? filePath_ : path;
        if (outPath.empty()) return false;

        std::ofstream f(outPath, std::ios::trunc);
        if (!f.is_open()) return false;

        auto bstr = [](bool v) { return v ? "true" : "false"; };
        f << "; OStimGTA scene cast presets (UTF-8)\n\n";

        char hexBuf[64];
        for (size_t i = 0; i < presets_.size(); ++i) {
            const SceneCastPreset& pr = presets_[i];
            f << "[Preset." << i << "]\n";
            f << "name=" << SavedCharacterStore::sanitizeName(pr.name) << "\n";
            f << "count=" << pr.actors.size() << "\n\n";

            for (size_t ai = 0; ai < pr.actors.size(); ++ai) {
                const SavedCharacter& sc = pr.actors[ai];
                FemaleAppearance fem = sc.femaleApp;
                MaleAppearance   mal = sc.maleApp;
                fem.clamp();
                mal.clamp();

                f << "[Preset." << i << ".Actor." << ai << "]\n";
                f << "name=" << SavedCharacterStore::sanitizeName(sc.name) << "\n";
                f << "isFemale=" << bstr(sc.isFemale) << "\n";
                f << "isPlayer=" << bstr(sc.isPlayer) << "\n";

                std::snprintf(hexBuf, sizeof(hexBuf), "0x%016llX",
                              static_cast<unsigned long long>(sc.modelKey));
                f << "modelKey=" << hexBuf << "\n";
                f << "lookIdx=" << sc.lookIdx << "\n";

                std::snprintf(hexBuf, sizeof(hexBuf), "0x%08X", sc.lookId);
                f << "lookId=" << hexBuf << "\n";

                std::snprintf(hexBuf, sizeof(hexBuf), "0x%08X", sc.filedHash);
                f << "filedHash=" << hexBuf << "\n";
                f << "keyGender=" << sc.keyGender << "\n";

                f << "pieces=";
                for (size_t pi = 0; pi < sc.pieces.size(); ++pi) {
                    const auto& p = sc.pieces[pi];
                    if (pi > 0) f << ",";
                    std::snprintf(hexBuf, sizeof(hexBuf), "%08X:%08X:%016llX:%08X:%d",
                                  p.item, p.cat,
                                  static_cast<unsigned long long>(p.keyLo),
                                  p.keyHi, p.hasKey ? 1 : 0);
                    f << hexBuf;
                }
                f << "\n";

                f << "exprs=";
                bool firstExpr = true;
                for (const auto& e : sc.exprs) {
                    if (!e.hash || !std::isfinite(e.val)) continue;
                    if (!firstExpr) f << ",";
                    firstExpr = false;
                    std::snprintf(hexBuf, sizeof(hexBuf), "%08X=%.5g", e.hash, e.val);
                    f << hexBuf;
                }
                f << "\n";

                f << "femaleNipples="     << bstr(fem.nipples)  << "\n";
                f << "femaleAreolaStyle=" << fem.areolaStyle    << "\n";
                f << "femaleGenitals="    << bstr(fem.genitals) << "\n";
                f << "femaleGenitalPack=" << fem.genitalPack    << "\n";
                f << "femalePubicStyle="  << fem.pubicStyle     << "\n";
                f << "maleGenitals="      << bstr(mal.genitals) << "\n";
                f << "malePubicStyle="    << mal.pubicStyle     << "\n\n";
            }
        }
        return f.good();
    }

    int add(SceneCastPreset pr) {
        if (pr.actors.empty()) return -1;
        pr.name = SavedCharacterStore::sanitizeName(pr.name);
        if (pr.name.empty()) {
            pr.name = nextAutoName(static_cast<int>(pr.actors.size()));
        }
        for (auto& a : pr.actors) {
            a.femaleApp.clamp();
            a.maleApp.clamp();
        }
        presets_.push_back(std::move(pr));
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return static_cast<int>(presets_.size()) - 1;
    }

    bool rename(size_t idx, const std::string& newName) {
        if (idx >= presets_.size()) return false;
        const std::string clean = SavedCharacterStore::sanitizeName(newName);
        if (clean.empty()) return false;
        presets_[idx].name = clean;
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return true;
    }

    bool remove(size_t idx) {
        if (idx >= presets_.size()) return false;
        presets_.erase(presets_.begin() + static_cast<std::ptrdiff_t>(idx));
        if (!filePath_.empty()) {
            save(filePath_);
        }
        return true;
    }

private:
    std::vector<SceneCastPreset> presets_;
    std::string                  filePath_;

    std::string nextAutoName(int actorCount) const {
        for (int n = 1; n < 10000; ++n) {
            const std::string cand = "Cast " + std::to_string(actorCount) + "P #" + std::to_string(n);
            bool taken = false;
            for (const auto& p : presets_) {
                if (p.name == cand) {
                    taken = true;
                    break;
                }
            }
            if (!taken) return cand;
        }
        return "Cast";
    }
};

}  // namespace ostim
