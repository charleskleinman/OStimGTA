// src/appearance_config.h — Configurable anatomy appearance profiles & preset persistence.
// Header-only, zero external dependencies, zero TLS / thread_local.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace ostim {

struct FemaleAppearance {
    bool nipples     = true;
    int  areolaStyle = -1;  // -1 = Auto/Native, 0..5 = 6 areola tones
    bool genitals    = true;
    int  genitalPack = -1;  // -1 = Auto per character, 0..2 = 3 female nudist packs (NPC)
    int  pubicStyle  = -1;  // -1 = Auto, 0 = Shaved, 1 = Light trimmed, 2 = Full 3D #1, 3 = Full 3D #2

    bool operator==(const FemaleAppearance& o) const = default;

    void clamp() {
        areolaStyle = std::clamp(areolaStyle, -1, 5);
        genitalPack = std::clamp(genitalPack, -1, 2);
        pubicStyle  = std::clamp(pubicStyle, -1, 3);
    }
};

struct MaleAppearance {
    bool genitals   = true;
    int  pubicStyle = -1;  // -1 = Auto, 0 = Shaved, 1 = Full 3D #1, 2 = Full 3D #2

    bool operator==(const MaleAppearance& o) const = default;

    void clamp() {
        pubicStyle = std::clamp(pubicStyle, -1, 2);
    }
};

struct AppearancePreset {
    std::string      name;
    FemaleAppearance female{};
    MaleAppearance   male{};
    bool             builtin   = false;
    int              builtinId = -1;  // 0..3 for built-in presets, -1 for user presets
};

class AppearancePresetStore {
public:
    AppearancePresetStore() {
        resetToBuiltins();
    }

    const std::vector<AppearancePreset>& presets() const { return presets_; }
    size_t count() const { return presets_.size(); }
    const std::string& filePath() const { return filePath_; }

    const AppearancePreset* get(size_t idx) const {
        return (idx < presets_.size()) ? &presets_[idx] : nullptr;
    }

    void resetToBuiltins() {
        presets_.clear();
        presets_.reserve(8);

        // 0: Auto (Default) — all -1 (Auto), nipples=true, genitals=true
        {
            AppearancePreset p{};
            p.name      = "Auto (Default)";
            p.female    = FemaleAppearance{};
            p.male      = MaleAppearance{};
            p.builtin   = true;
            p.builtinId = 0;
            presets_.push_back(std::move(p));
        }
        // 1: Smooth (Shaved) — pubicStyle=0 (F & M), nipples=true, genitals=true, areola/pack Auto
        {
            AppearancePreset p{};
            p.name              = "Smooth (Shaved)";
            p.female.nipples    = true;
            p.female.genitals   = true;
            p.female.pubicStyle = 0;
            p.male.genitals     = true;
            p.male.pubicStyle   = 0;
            p.builtin           = true;
            p.builtinId         = 1;
            presets_.push_back(std::move(p));
        }
        // 2: Natural (Trimmed) — F pubicStyle=1 (light trimmed), M pubicStyle=1 (3D #1), rest Auto/On
        {
            AppearancePreset p{};
            p.name              = "Natural (Trimmed)";
            p.female.nipples    = true;
            p.female.genitals   = true;
            p.female.pubicStyle = 1;
            p.male.genitals     = true;
            p.male.pubicStyle   = 1;
            p.builtin           = true;
            p.builtinId         = 2;
            presets_.push_back(std::move(p));
        }
        // 3: Full (3D Bush) — F pubicStyle=2 (3D #1), M pubicStyle=2 (3D #2), rest Auto/On
        {
            AppearancePreset p{};
            p.name              = "Full (3D Bush)";
            p.female.nipples    = true;
            p.female.genitals   = true;
            p.female.pubicStyle = 2;
            p.male.genitals     = true;
            p.male.pubicStyle   = 2;
            p.builtin           = true;
            p.builtinId         = 3;
            presets_.push_back(std::move(p));
        }
    }

    bool loadPresets(const std::string& path) {
        filePath_ = path;
        resetToBuiltins();
        if (path.empty()) return false;

        std::ifstream f(path);
        if (!f.is_open()) return false;

        bool hasSection = false;
        AppearancePreset cur{};

        auto flushCur = [&]() {
            if (!hasSection) return;
            cur.female.clamp();
            cur.male.clamp();
            cur.builtin   = false;
            cur.builtinId = -1;
            if (cur.name.empty()) {
                cur.name = nextAutoPresetName();
            }
            presets_.push_back(std::move(cur));
            cur        = AppearancePreset{};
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
                cur        = AppearancePreset{};
                hasSection = true;
                continue;
            }
            if (!hasSection) continue;

            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = toUpperAscii(trim(s.substr(0, eq)));
            const std::string val = trim(s.substr(eq + 1));

            if      (key == "NAME")              cur.name               = sanitizeName(val);
            else if (key == "FEMALENIPPLES")     cur.female.nipples     = parseBool(val, cur.female.nipples);
            else if (key == "FEMALEAREOLASTYLE") cur.female.areolaStyle = parseInt(val, cur.female.areolaStyle, -1, 5);
            else if (key == "FEMALEGENITALS")    cur.female.genitals    = parseBool(val, cur.female.genitals);
            else if (key == "FEMALEGENITALPACK") cur.female.genitalPack = parseInt(val, cur.female.genitalPack, -1, 2);
            else if (key == "FEMALEPUBICSTYLE")  cur.female.pubicStyle  = parseInt(val, cur.female.pubicStyle, -1, 3);
            else if (key == "MALEGENITALS")      cur.male.genitals      = parseBool(val, cur.male.genitals);
            else if (key == "MALEPUBICSTYLE")    cur.male.pubicStyle    = parseInt(val, cur.male.pubicStyle, -1, 2);
        }
        flushCur();
        return true;
    }

    bool savePresets(const std::string& path = {}) const {
        const std::string outPath = path.empty() ? filePath_ : path;
        if (outPath.empty()) return false;

        std::ofstream f(outPath, std::ios::trunc);
        if (!f.is_open()) return false;

        auto bstr = [](bool v) { return v ? "true" : "false"; };
        f << "; OStimGTA user appearance presets (UTF-8)\n\n";

        int userIdx = 1;
        for (const AppearancePreset& p : presets_) {
            if (p.builtin) continue;
            FemaleAppearance fem = p.female;
            MaleAppearance   mal = p.male;
            fem.clamp();
            mal.clamp();

            f << "[Preset_" << userIdx++ << "]\n";
            f << "name="              << sanitizeName(p.name) << "\n";
            f << "femaleNipples="     << bstr(fem.nipples)    << "\n";
            f << "femaleAreolaStyle=" << fem.areolaStyle      << "\n";
            f << "femaleGenitals="    << bstr(fem.genitals)   << "\n";
            f << "femaleGenitalPack=" << fem.genitalPack      << "\n";
            f << "femalePubicStyle="  << fem.pubicStyle       << "\n";
            f << "maleGenitals="      << bstr(mal.genitals)   << "\n";
            f << "malePubicStyle="    << mal.pubicStyle       << "\n\n";
        }
        return f.good();
    }

    // Appends a new user preset (auto-named "Preset N" when customName is empty).
    // Returns the index of the newly created preset in presets().
    int createUserPreset(const FemaleAppearance& female,
                         const MaleAppearance& male,
                         const std::string& customName = {}) {
        AppearancePreset p{};
        p.name      = customName.empty() ? nextAutoPresetName() : sanitizeName(customName);
        if (p.name.empty()) p.name = nextAutoPresetName();
        p.female    = female;
        p.male      = male;
        p.female.clamp();
        p.male.clamp();
        p.builtin   = false;
        p.builtinId = -1;

        presets_.push_back(std::move(p));
        if (!filePath_.empty()) {
            savePresets(filePath_);
        }
        return static_cast<int>(presets_.size()) - 1;
    }

    bool overwriteUserPreset(size_t idx,
                             const FemaleAppearance& female,
                             const MaleAppearance& male) {
        if (idx >= presets_.size() || presets_[idx].builtin) return false;
        presets_[idx].female = female;
        presets_[idx].male   = male;
        presets_[idx].female.clamp();
        presets_[idx].male.clamp();
        if (!filePath_.empty()) {
            savePresets(filePath_);
        }
        return true;
    }

    bool deleteUserPreset(size_t idx) {
        if (idx >= presets_.size() || presets_[idx].builtin) return false;
        presets_.erase(presets_.begin() + static_cast<std::ptrdiff_t>(idx));
        if (!filePath_.empty()) {
            savePresets(filePath_);
        }
        return true;
    }

private:
    std::vector<AppearancePreset> presets_;
    std::string                   filePath_;

    std::string nextAutoPresetName() const {
        for (int n = 1; n < 10000; ++n) {
            const std::string cand = "Preset " + std::to_string(n);
            bool taken = false;
            for (const auto& p : presets_) {
                if (p.name == cand) {
                    taken = true;
                    break;
                }
            }
            if (!taken) return cand;
        }
        return "Preset";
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
};

}  // namespace ostim
