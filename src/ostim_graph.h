// src/ostim_graph.h — OStim scene graph, actions, translations, animation manifest & BFS router.
#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "json_mini.h"

namespace ostim {

// Zero-TLS lock-free xorshift64* PRNG (avoids MSVC .tls bloat from thread_local std::mt19937)
namespace rng {

inline std::atomic<uint64_t> g_state{0};

inline uint64_t nextU64() {
    uint64_t x = g_state.load(std::memory_order_relaxed);
    if (x == 0) {
        const uint64_t t = static_cast<uint64_t>(
            std::chrono::high_resolution_clock::now().time_since_epoch().count());
        uint64_t seed = t ^ (reinterpret_cast<uintptr_t>(&g_state) * 0x9E3779B97F4A7C15ULL) ^ 0xA0761D6478BD642FULL;
        if (seed == 0) seed = 0x9E3779B97F4A7C15ULL;
        uint64_t zero = 0;
        if (g_state.compare_exchange_strong(zero, seed, std::memory_order_relaxed)) {
            x = seed;
        } else {
            x = zero;
        }
    }
    for (;;) {
        uint64_t y = x;
        y ^= y >> 12;
        y ^= y << 25;
        y ^= y >> 27;
        if (y == 0) y = 0x9E3779B97F4A7C15ULL;
        if (g_state.compare_exchange_weak(x, y, std::memory_order_relaxed)) {
            return y * 0x2545F4914F6CDD1DULL;
        }
        if (x == 0) x = 0x9E3779B97F4A7C15ULL;
    }
}

inline size_t nextIndex(size_t count) {
    return (count > 1) ? static_cast<size_t>(nextU64() % count) : 0;
}

inline float nextFloat(float lo, float hi) {
    const double u = static_cast<double>(nextU64() >> 11) * (1.0 / 9007199254740992.0);
    return lo + static_cast<float>(u) * (hi - lo);
}

}  // namespace rng

namespace strutil {

inline std::string toLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

inline std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

inline std::string formatActorPlaceholders(std::string text, const std::vector<std::string>& actorNames) {
    if (actorNames.empty()) return text;
    for (size_t i = 0; i < actorNames.size(); ++i) {
        const std::string tok = "{" + std::to_string(i) + "}";
        // Fix missing apostrophe in English OStim nav strings like "hold {1}s chin" -> "hold Партнёр's chin"
        text = replaceAll(std::move(text), tok + "s ", actorNames[i] + "'s ");
        text = replaceAll(std::move(text), tok, actorNames[i]);
    }
    return text;
}

// Skyrim units -> GTA VI meters (1 Skyrim unit ~ 1/70 m)
constexpr float kSkyrimToMeters = 1.0f / 70.0f;

// Normalize OStim furniture hierarchy so "bed" matches "singlebed"/"doublebed"/"bedroll", etc.
inline std::string canonicalFurniture(std::string f) {
    f = toLower(trim(f));
    if (f == "none" || f == "ground") return "";
    return f;
}

inline bool furnitureMatches(const std::string& nodeFurnRaw, const std::string& spotFurnRaw) {
    const std::string nf = canonicalFurniture(nodeFurnRaw);
    const std::string sf = canonicalFurniture(spotFurnRaw);
    if (sf.empty()) {
        return nf.empty();
    }
    if (nf == sf) return true;
    // Hierarchy matching (matches OStimNG furniture supertypes)
    if (sf == "bed") {
        return nf == "bed" || nf == "doublebed" || nf == "singlebed" || nf == "bedroll";
    }
    if (sf == "doublebed" || sf == "singlebed") {
        return nf == sf || nf == "bed";
    }
    if (sf == "bench") {
        return nf == "bench" || nf == "chair";
    }
    if (sf == "table") {
        return nf == "table" || nf == "alchemytable" || nf == "enchantingtable";
    }
    if (sf == "car_hood" || sf == "car_trunk") {
        return nf == sf || nf == "table" || nf == "bench" || nf == "wall" || nf == "bed";
    }
    if (sf == "car_backseat") {
        return nf == sf || nf == "bench" || nf == "bed" || nf == "chair" || nf == "doublebed" || nf == "singlebed";
    }
    if (sf == "car_interior" || sf == "vehicle") {
        return nf == sf || nf == "chair" || nf == "bench" || nf == "bed";
    }
    return false;
}

}  // namespace strutil

// ============================================================================
//  Scene search (SEARCH_MENU): every query word must match a word of a precomputed per-scene key
// ============================================================================
namespace scene_search {

// Query words shorter than this must match the START of a key word ("ffm" must not hit "xfffmistress",
// "bj" must not hit "boobjob"); longer ones may occur anywhere ("cowgirl" also finds "Reversecowgirl").
constexpr int kAnywhereMinLen = 4;
constexpr int kMaxQueryWords  = 16;
constexpr int kWordCap        = 128;

// Writes the lowercase words of s[0..n) to out, separated by single spaces; returns the length written (truncated
// at cap - 1, always NUL-terminated). Anything that is not a letter, digit or UTF-8 byte separates words. With
// splitParts words also break between letters and digits and at camelCase / acronym boundaries:
// "PackFFFMistress-2" -> "pack fff mistress 2", "OStim2PDoggyStyleMF" -> "o stim 2 p doggy style mf".
inline int splitWords(const char* s, size_t n, bool splitParts, char* out, int cap) {
    enum : int { kSep = 0, kLower, kUpper, kDigit, kOther };
    auto cls = [](unsigned char c) -> int {
        if (c >= 'a' && c <= 'z') return kLower;
        if (c >= 'A' && c <= 'Z') return kUpper;
        if (c >= '0' && c <= '9') return kDigit;
        return (c >= 0x80) ? kOther : kSep;
    };
    if (out == nullptr || cap <= 0) return 0;
    int  len    = 0;
    bool inWord = false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const int k = cls(c);
        if (k == kSep) {
            inWord = false;
            continue;
        }
        if (inWord && splitParts) {
            const int p  = cls(static_cast<unsigned char>(s[i - 1]));
            const int nx = (i + 1 < n) ? cls(static_cast<unsigned char>(s[i + 1])) : kSep;
            if ((p == kDigit) != (k == kDigit) || (p == kLower && k == kUpper) ||
                (p == kUpper && k == kUpper && nx == kLower)) {
                inWord = false;
            }
        }
        if (!inWord) {
            if (len > 0) {
                if (len + 1 >= cap) break;
                out[len++] = ' ';
            }
            inWord = true;
        }
        if (len + 1 >= cap) break;
        out[len++] = static_cast<char>(k == kUpper ? (c + ('a' - 'A')) : c);
    }
    out[len] = '\0';
    return len;
}

// True if w[0..len) occurs in key starting at the beginning of a key word.
inline bool startsKeyWord(const std::string& key, const char* w, size_t len) {
    if (len == 0) return true;
    if (key.size() < len) return false;
    const size_t last = key.size() - len;
    for (size_t i = 0; i <= last; ++i) {
        if (i > 0 && key[i - 1] != ' ') continue;
        if (key.compare(i, len, w, len) == 0) return true;
    }
    return false;
}

// Search key of one scene: the words of its display name, of its file id (split into parts and as whole runs) and
// its pack name. Each source is added only once, so "tt_fm_regular" is not repeated.
inline std::string buildKey(const std::string& name, const std::string& rawId, const std::string& pack) {
    std::string key;
    std::string buf;
    auto add = [&](const std::string& src, bool parts) {
        buf.assign(src.size() * 2 + 2, '\0');
        const int len = splitWords(src.data(), src.size(), parts, buf.data(), static_cast<int>(buf.size()));
        if (len <= 0) return;
        const size_t ulen = static_cast<size_t>(len);
        for (size_t i = 0; i + ulen <= key.size(); ++i) {  // whole source already present as a word run?
            if ((i == 0 || key[i - 1] == ' ') && (i + ulen == key.size() || key[i + ulen] == ' ') &&
                key.compare(i, ulen, buf.data(), ulen) == 0) {
                return;
            }
        }
        if (!key.empty()) key.push_back(' ');
        key.append(buf.data(), ulen);
    };
    add(name, true);
    add(rawId, true);
    add(rawId, false);
    add(pack, false);
    return key;
}

// Long forms of common abbreviations (scene names spell them out: "Blowjob", "Reverse Cowgirl", ...).
inline const char* const* abbreviationLongForms(const char* w, size_t len) {
    static const char* const kBj[]  = {"blowjob", nullptr};
    static const char* const kHj[]  = {"handjob", "hand job", nullptr};
    static const char* const kFj[]  = {"footjob", nullptr};
    static const char* const kTj[]  = {"titfuck", "boobjob", nullptr};
    static const char* const kCg[]  = {"cowgirl", nullptr};
    static const char* const kRcg[] = {"reverse cowgirl", "reversecowgirl", "rev cowgirl", nullptr};
    static const char* const kGb[]  = {"gangbang", nullptr};
    struct Entry { const char* abbr; const char* const* forms; };
    static const Entry kTable[] = {
        {"bj", kBj}, {"hj", kHj}, {"fj", kFj}, {"tj", kTj}, {"cg", kCg}, {"rcg", kRcg}, {"gb", kGb},
    };
    for (const Entry& e : kTable) {
        if (std::strlen(e.abbr) == len && std::memcmp(e.abbr, w, len) == 0) return e.forms;
    }
    return nullptr;
}

// One prepared query word.
struct QueryWord {
    char               text[kWordCap] = {};
    int                len     = 0;
    int                females = -1;        // >= 0: gender code ("ffm", "mf", "fff"): f/m counts must match exactly
    int                males   = 0;
    const char* const* forms   = nullptr;   // long forms of an abbreviation (nullptr-terminated)
};

// Splits the typed query at spaces/tabs and prepares each word; returns the number of words (<= maxWords).
inline int parseQuery(const char* query, int queryLen, QueryWord* out, int maxWords) {
    int count = 0;
    int i = 0;
    while (query != nullptr && i < queryLen && count < maxWords) {
        while (i < queryLen && (query[i] == ' ' || query[i] == '\t')) ++i;
        const int start = i;
        while (i < queryLen && query[i] != ' ' && query[i] != '\t') ++i;
        if (i <= start) continue;
        QueryWord& q = out[count];
        q = QueryWord{};
        q.len = splitWords(query + start, static_cast<size_t>(i - start), true, q.text, kWordCap);
        if (q.len <= 0) continue;  // e.g. a lone "-"
        int f = 0;
        int m = 0;
        for (int k = 0; k < q.len; ++k) {
            if (q.text[k] == 'f') ++f;
            else if (q.text[k] == 'm') ++m;
        }
        if (q.len >= 2 && f + m == q.len) {
            q.females = f;
            q.males   = m;
        }
        q.forms = abbreviationLongForms(q.text, static_cast<size_t>(q.len));
        ++count;
    }
    return count;
}

inline bool textMatches(const std::string& key, const char* w, size_t len) {
    if (len >= static_cast<size_t>(kAnywhereMinLen)) {
        return std::string_view(key).find(std::string_view(w, len)) != std::string_view::npos;
    }
    return startsKeyWord(key, w, len);
}

inline bool wordMatches(const std::string& key, const QueryWord& q) {
    if (q.females >= 0) {  // a key word made only of f/m with the same counts ("ffm" = "fmf" = "mff")
        size_t i = 0;
        while (i < key.size()) {
            int f = 0;
            int m = 0;
            bool genderWord = true;
            size_t j = i;
            for (; j < key.size() && key[j] != ' '; ++j) {
                if (key[j] == 'f') ++f;
                else if (key[j] == 'm') ++m;
                else genderWord = false;
            }
            if (genderWord && f == q.females && m == q.males) return true;
            i = j + 1;
        }
        return false;
    }
    if (textMatches(key, q.text, static_cast<size_t>(q.len))) return true;
    if (q.forms != nullptr) {
        for (const char* const* f = q.forms; *f != nullptr; ++f) {
            if (textMatches(key, *f, std::strlen(*f))) return true;
        }
    }
    return false;
}

inline bool matchesAll(const std::string& key, const QueryWord* words, int count) {
    for (int i = 0; i < count; ++i) {
        if (!wordMatches(key, words[i])) return false;
    }
    return true;
}

}  // namespace scene_search

// ============================================================================
//  Action Definitions (data/actions/*.json)
// ============================================================================
struct ActionRoleDef {
    float                    stimulation        = 0.0f;
    float                    maxStimulation     = 100.0f;
    bool                     fullStrip          = false;
    std::vector<int>         strippingSlots;
    uint32_t                 strippingMask      = 0;  // bit (slot - 30) for slots 30..61
    bool                     moan               = false;
    bool                     talk               = false;
    bool                     muffled            = false;
    std::string              expressionOverride;
    std::vector<std::string> requirements;
};

struct ActionDef {
    std::string              id;       // lowercase stem
    std::vector<std::string> aliases;  // lowercase
    ActionRoleDef            actor;
    ActionRoleDef            target;
    ActionRoleDef            performer;
    std::vector<std::string> tags;
    std::string              soundKind = "none";  // "thrust", "suck", "spank", "hj", "none"
    std::string              peakActorBone;
    std::string              peakTargetBone;

    bool hasTag(const std::string& tagLower) const {
        for (const auto& t : tags) {
            if (t == tagLower) return true;
        }
        return false;
    }
};

// ============================================================================
//  Scene Graph Definitions (data/scenes/**/*.json)
// ============================================================================
struct SpeedEntry {
    std::string anim;
    float       playbackSpeed = 1.0f;
    float       displaySpeed  = 1.0f;
};

struct SceneOffset {
    float x   = 0.0f;  // meters
    float y   = 0.0f;  // meters
    float z   = 0.0f;  // meters
    float rot = 0.0f;  // degrees
};

struct SceneActorDef {
    std::string                        intendedSex;
    float                              scale              = 1.0f;
    SceneOffset                        offset{};
    int                                sosBend            = 0;
    bool                               feetOnGround       = false;
    int                                animationIndex     = -1;  // -1 => use actor slot index
    bool                               singleSpeed        = false;
    bool                               noStrip            = false;
    bool                               moan               = false;
    bool                               talk               = false;
    bool                               muffled            = false;
    std::string                        expressionOverride;
    int                                expressionAction   = -1;  // index into actions[] that picks the facial expression
    float                              lookUp             = 0.0f;
    float                              lookDown           = 0.0f;
    float                              lookLeft           = 0.0f;
    float                              lookRight          = 0.0f;
    std::vector<std::string>           tags;
    std::map<std::string, std::string> autoTransitions;

    bool hasTag(const std::string& tagLower) const {
        for (const auto& t : tags) {
            if (t == tagLower) return true;
        }
        return false;
    }
};

struct SceneActionRef {
    std::string type;       // lowercase action id or alias
    int         actor     = 0;
    int         target    = -1;
    int         performer = -1;
};

struct NavOption {
    std::string              destination;     // lowercase final destination node id
    std::string              rawDestination;  // lowercase immediate target in JSON
    std::string              description;     // localized text (may still contain {0}/{1})
    std::string              descriptionKey;  // raw JSON string (e.g. "$ostim_nav_...")
    std::string              icon;
    int                      priority = 0;
    std::vector<std::string> routeNodes;      // lowercase sequence [transition..., destination]
};

struct SceneNode {
    std::string                        id;  // lowercase stem
    std::string                        displayName;
    std::string                        rawName;
    std::string                        modpack;
    float                              lengthSec                = 2.0f;
    std::vector<SpeedEntry>            speeds;
    int                                defaultSpeed             = 0;
    bool                               isTransition             = false;
    std::string                        destination;             // lowercase
    std::string                        origin;                  // lowercase
    bool                               noRandomSelection        = false;
    std::string                        furnitureType;           // lowercase, "" for ground/none
    SceneOffset                        offset{};
    bool                               scaleOffsetWithFurniture = false;
    std::vector<std::string>           tags;
    std::vector<SceneActorDef>         actors;
    std::vector<SceneActionRef>        actions;
    std::vector<NavOption>             navigations;
    std::map<std::string, std::string> autoTransitions;
    bool                               hasAnimation             = false;
    std::string                        fileStem;                // JSON file name without extension, original case

    // Linear "Next" sequence (set by linkGraph): staged packs chain one position as
    // X-1 -> X-2 -> ... -> X-N with "Next" / "Next(climax)" navigations. seqPos = 0 for scenes outside such a
    // chain (pack hub idles and free-form packs such as OStim or OARE).
    std::string                        seqHead;                 // first scene id of the sequence
    std::string                        seqNext;                 // next scene id ("" for the last one)
    int                                seqPos                   = 0;  // 1-based position
    int                                seqLen                   = 0;  // scenes in the sequence (>= 2)

    int actorCount() const { return static_cast<int>(actors.size()); }

    bool hasTag(const std::string& tagLower) const {
        for (const auto& t : tags) {
            if (t == tagLower) return true;
        }
        return false;
    }

    bool isIdle() const { return hasTag("idle"); }
    bool isIntro() const { return hasTag("intro"); }
};

struct AnimAnnotationMeta {
    float       time = 0.0f;
    std::string text;
};

struct AnimClipMeta {
    float                           duration = 2.0f;
    float                           fps      = 30.0f;
    uint32_t                        frames   = 0;
    uint16_t                        numBones = 0;
    bool                            looping  = true;
    std::vector<AnimAnnotationMeta> annotations;
};

struct GraphLoadStats {
    double totalMs              = 0.0;
    double translationsMs       = 0.0;
    double animManifestMs       = 0.0;
    double actionsMs            = 0.0;
    double scenesMs             = 0.0;
    double linkMs               = 0.0;
    size_t manifestClips        = 0;
    size_t diskOnlyClips        = 0;
    size_t missingManifestClips = 0;
    size_t sequences            = 0;  // linear "Next" sequences found by linkGraph
    size_t sequencedScenes      = 0;  // playable scenes that belong to one of them
};

// ============================================================================
//  GraphTable — Loader, Translator, Linker & Query Engine
// ============================================================================
class GraphTable {
public:
    bool load(const std::string& baseDir) {
        using Clock = std::chrono::steady_clock;
        auto elapsedMs = [](Clock::time_point a, Clock::time_point b) -> double {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };

        const auto tStart = Clock::now();
        clear();
        baseDir_ = baseDir;
        while (!baseDir_.empty() && (baseDir_.back() == '\\' || baseDir_.back() == '/')) {
            baseDir_.pop_back();
        }

        const auto root = json_detail::utf8Path(baseDir_);
        std::error_code ec;
        if (!std::filesystem::exists(root, ec)) {
            return false;
        }

        const auto t0 = Clock::now();
        loadTranslations(root / "translations");
        const auto t1 = Clock::now();
        loadAnimManifest(root / "animations");
        const auto t2 = Clock::now();
        loadActions(root / "data" / "actions");
        const auto t3 = Clock::now();
        loadScenes(root / "data" / "scenes");
        const auto t4 = Clock::now();
        linkGraph();
        const auto t5 = Clock::now();

        loadStats_.translationsMs = elapsedMs(t0, t1);
        loadStats_.animManifestMs = elapsedMs(t1, t2);
        loadStats_.actionsMs      = elapsedMs(t2, t3);
        loadStats_.scenesMs       = elapsedMs(t3, t4);
        loadStats_.linkMs         = elapsedMs(t4, t5);
        loadStats_.totalMs        = elapsedMs(tStart, t5);
        return !nodes_.empty();
    }

    void clear() {
        translations_.clear();
        actions_.clear();
        actionAliasMap_.clear();
        nodes_.clear();
        nodeOrder_.clear();
        animMeta_.clear();
        pendingInboundNavs_.clear();
        packPlayableCounts_.clear();
        loadStats_          = GraphLoadStats{};
        playableSceneCount_ = 0;
    }

    const std::string& baseDir() const { return baseDir_; }

    // Translates "$Key" or "$Key{1}" and substitutes {0}, {1} with actorNames if provided.
    std::string translate(const std::string& s, const std::vector<std::string>& actorNames = {}) const {
        if (s.empty()) return s;
        std::string resolved = s;

        if (s[0] == '$') {
            const std::string keyLower = strutil::toLower(s);
            auto it = translations_.find(keyLower);
            if (it != translations_.end()) {
                resolved = it->second;
            } else {
                // Parameterized OStim translation key, e.g. "$ostim_nav_bendover_t{1}"
                // stored in ONav_ENGLISH.txt as "$ostim_nav_bendover_t{}\tbend {{}} over"
                const size_t lb = s.find('{');
                const size_t rb = (lb != std::string::npos) ? s.find('}', lb + 1) : std::string::npos;
                if (lb != std::string::npos && rb != std::string::npos && rb > lb + 1) {
                    const std::string filler = s.substr(lb + 1, rb - lb - 1);
                    const std::string tmplKey = strutil::toLower(s.substr(0, lb + 1) + "}" + s.substr(rb + 1));
                    auto it2 = translations_.find(tmplKey);
                    if (it2 != translations_.end()) {
                        resolved = strutil::replaceAll(it2->second, "{{}}", "{" + filler + "}");
                    } else {
                        resolved = s.substr(1);
                    }
                } else {
                    // Fallback: strip leading '$'
                    resolved = s.substr(1);
                }
            }
        }

        if (!actorNames.empty()) {
            resolved = strutil::formatActorPlaceholders(std::move(resolved), actorNames);
        }
        return resolved;
    }

    const ActionDef* findAction(const std::string& idOrAlias) const {
        const std::string k = strutil::toLower(idOrAlias);
        auto it = actions_.find(k);
        if (it != actions_.end()) return &it->second;
        auto itAlias = actionAliasMap_.find(k);
        if (itAlias != actionAliasMap_.end()) {
            auto it2 = actions_.find(itAlias->second);
            if (it2 != actions_.end()) return &it2->second;
        }
        return nullptr;
    }

    const SceneNode* findNode(const std::string& id) const {
        const std::string k = strutil::toLower(id);
        auto it = nodes_.find(k);
        return (it != nodes_.end()) ? &it->second : nullptr;
    }

    const AnimClipMeta* findAnimMeta(const std::string& animStem) const {
        const std::string k = strutil::toLower(animStem);
        auto it = animMeta_.find(k);
        return (it != animMeta_.end()) ? &it->second : nullptr;
    }

    bool hasAnimClip(const std::string& animStem) const {
        return findAnimMeta(animStem) != nullptr;
    }

    // Returns lowercase "<speed.anim>_<animIdx>" stem matching dist/OStimGTA/animations/*.oanim
    std::string animFileFor(const SceneNode& node, int speedIdx, int actorSlot) const {
        if (node.speeds.empty()) return "";
        int effSpeed = std::clamp(speedIdx, 0, static_cast<int>(node.speeds.size()) - 1);
        int animIdx  = (actorSlot >= 0) ? actorSlot : 0;

        if (actorSlot >= 0 && actorSlot < static_cast<int>(node.actors.size())) {
            const SceneActorDef& a = node.actors[static_cast<size_t>(actorSlot)];
            if (a.singleSpeed) effSpeed = 0;
            if (a.animationIndex >= 0) animIdx = a.animationIndex;
        }

        const std::string base = strutil::toLower(node.speeds[static_cast<size_t>(effSpeed)].anim);
        std::string stem = base + "_" + std::to_string(animIdx);
        if (!animMeta_.empty() && animMeta_.find(stem) == animMeta_.end()) {
            // Graceful fallback if singleSpeed/custom animIdx wasn't present for this speed
            const std::string alt0 = strutil::toLower(node.speeds[0].anim) + "_" + std::to_string(animIdx);
            if (animMeta_.find(alt0) != animMeta_.end()) return alt0;
            if (actorSlot >= 0 && animIdx != actorSlot) {
                const std::string altSlot = base + "_" + std::to_string(actorSlot);
                if (animMeta_.find(altSlot) != animMeta_.end()) return altSlot;
            }
        }
        return stem;
    }

    std::vector<const SceneNode*> getNodesFor(int actorCount, const std::string& furnitureType = "") const {
        std::vector<const SceneNode*> out;
        for (const std::string& id : nodeOrder_) {
            const SceneNode& n = nodes_.at(id);
            if (n.isTransition || !n.hasAnimation) continue;
            if (actorCount > 0 && n.actorCount() != actorCount) continue;
            if (!strutil::furnitureMatches(n.furnitureType, furnitureType)) continue;
            out.push_back(&n);
        }
        return out;
    }

    std::vector<const SceneNode*> searchNodes(int actorCount,
                                              const std::string& query,
                                              const std::string& tagFilter = "") const {
        const std::string qLower = strutil::toLower(strutil::trim(query));
        const std::string tLower = strutil::toLower(strutil::trim(tagFilter));

        std::vector<const SceneNode*> out;
        for (const std::string& id : nodeOrder_) {
            const SceneNode& n = nodes_.at(id);
            if (n.isTransition || !n.hasAnimation) continue;
            if (actorCount > 0 && n.actorCount() != actorCount) continue;

            if (!tLower.empty()) {
                bool tagOk = n.hasTag(tLower);
                if (!tagOk) {
                    for (const auto& acRef : n.actions) {
                        if (acRef.type == tLower) { tagOk = true; break; }
                        if (const ActionDef* ad = findAction(acRef.type)) {
                            if (ad->id == tLower || ad->hasTag(tLower)) { tagOk = true; break; }
                        }
                    }
                }
                if (!tagOk && strutil::canonicalFurniture(n.furnitureType) == tLower) {
                    tagOk = true;
                }
                if (!tagOk) continue;
            }

            if (!qLower.empty()) {
                const std::string nameLower = strutil::toLower(n.displayName);
                bool match = (n.id.find(qLower) != std::string::npos) ||
                             (nameLower.find(qLower) != std::string::npos);
                if (!match) {
                    for (const auto& tg : n.tags) {
                        if (tg.find(qLower) != std::string::npos) { match = true; break; }
                    }
                }
                if (!match) {
                    for (const auto& acRef : n.actions) {
                        if (acRef.type.find(qLower) != std::string::npos) { match = true; break; }
                    }
                }
                if (!match) continue;
            }

            out.push_back(&n);
        }
        return out;
    }

    const SceneNode* getRandomStartNode(int actorCount, const std::string& furnitureType = "") const {
        auto collect = [&](const std::string& furn, bool requireIntro, bool requireIdle) {
            std::vector<const SceneNode*> pool;
            for (const std::string& id : nodeOrder_) {
                const SceneNode& n = nodes_.at(id);
                if (n.isTransition || !n.hasAnimation || n.noRandomSelection) continue;
                if (actorCount > 0 && n.actorCount() != actorCount) continue;
                if (!strutil::furnitureMatches(n.furnitureType, furn)) continue;
                if (requireIntro && !n.isIntro()) continue;
                if (requireIdle && !n.isIdle()) continue;
                pool.push_back(&n);
            }
            return pool;
        };

        std::vector<const SceneNode*> pool = collect(furnitureType, true, true);
        if (pool.empty()) pool = collect(furnitureType, false, true);
        if (pool.empty()) pool = collect(furnitureType, false, false);
        if (pool.empty() && !furnitureType.empty()) {
            // Fall back to ground scenes if no scenes exist for this furniture + actorCount
            pool = collect("", true, true);
            if (pool.empty()) pool = collect("", false, true);
            if (pool.empty()) pool = collect("", false, false);
        }
        if (pool.empty()) return nullptr;

        return pool[rng::nextIndex(pool.size())];
    }

    // BFS over navigations (expanding intermediate transition nodes in routeNodes).
    std::vector<const SceneNode*> findRoute(const SceneNode* from,
                                            const SceneNode* to,
                                            int maxDepth = 6) const {
        if (!from || !to) return {};
        if (from->id == to->id) return {to};

        struct Step {
            std::string              parentId;
            std::vector<std::string> edgeNodes;
        };

        std::unordered_map<std::string, Step> visited;
        std::queue<std::pair<const SceneNode*, int>> q;

        visited[from->id] = {};
        q.push({from, 0});

        bool found = false;
        while (!q.empty()) {
            const auto [cur, depth] = q.front();
            q.pop();
            if (depth >= maxDepth) continue;

            for (const NavOption& nav : cur->navigations) {
                const std::string& dstId = nav.destination;
                if (dstId.empty() || visited.count(dstId)) continue;
                const SceneNode* dstNode = findNode(dstId);
                if (!dstNode || !dstNode->hasAnimation) continue;

                std::vector<std::string> edge = nav.routeNodes;
                if (edge.empty()) edge.push_back(dstId);

                visited[dstId] = Step{cur->id, std::move(edge)};
                if (dstId == to->id) {
                    found = true;
                    break;
                }
                q.push({dstNode, depth + 1});
            }
            if (found) break;
        }

        if (!found) return {};

        std::vector<std::vector<std::string>> chunks;
        std::string cur = to->id;
        while (cur != from->id) {
            auto it = visited.find(cur);
            if (it == visited.end() || it->second.parentId.empty()) break;
            chunks.push_back(it->second.edgeNodes);
            cur = it->second.parentId;
        }
        std::reverse(chunks.begin(), chunks.end());

        std::vector<const SceneNode*> route;
        for (const auto& chunk : chunks) {
            for (const std::string& nid : chunk) {
                if (const SceneNode* n = findNode(nid)) {
                    if (route.empty() || route.back() != n) {
                        route.push_back(n);
                    }
                }
            }
        }
        return route;
    }

    bool isNodeSexual(const SceneNode& node) const {
        for (const auto& acRef : node.actions) {
            if (const ActionDef* ad = findAction(acRef.type)) {
                if (ad->hasTag("sexual") || ad->hasTag("intercourse") || ad->hasTag("oral") ||
                    ad->actor.stimulation >= 0.4f || ad->target.stimulation >= 0.4f) {
                    return true;
                }
            }
        }
        return false;
    }

    size_t sceneCount()         const { return nodes_.size(); }
    size_t playableSceneCount() const { return playableSceneCount_; }
    size_t actionCount()        const { return actions_.size(); }
    size_t animCount()          const { return animMeta_.size(); }
    size_t translationCount()   const { return translations_.size(); }
    const GraphLoadStats& loadStats() const { return loadStats_; }
    const std::map<std::string, size_t>& packPlayableCounts() const { return packPlayableCounts_; }

private:
    struct PendingInboundNav {
        std::string originId;
        NavOption   opt;
    };

#pragma pack(push, 1)
    struct OAnimHeaderPod {
        char     magic[4];         // "OANM"
        uint32_t version;          // 1
        uint32_t flags;            // bit0 = root motion, bit1 = looping
        float    duration;         // seconds
        float    fps;              // sample rate
        uint32_t numFrames;        // >= 1
        uint16_t numBones;         // <= 56
        uint16_t numAnnotations;   // timed annotation count
        float    skyPelvisHeight;
        uint32_t reserved[4];
    };
#pragma pack(pop)
    static_assert(sizeof(OAnimHeaderPod) == 48, "OAnimHeaderPod must be 48 bytes");

    static bool loadJsonPathFast(const std::filesystem::path& path, JsonValue& out) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const std::streamoff sz = f.tellg();
        if (sz <= 0 || sz > 128LL * 1024LL * 1024LL) return false;
        std::string buf(static_cast<size_t>(sz), '\0');
        f.seekg(0, std::ios::beg);
        if (!f.read(buf.data(), sz)) return false;
        return parseJson(buf, out, nullptr);
    }

    static bool readOAnimHeaderMeta(const std::filesystem::path& path, AnimClipMeta& outMeta) {
        std::ifstream f(path, std::ios::binary);
        if (!f.is_open()) return false;
        OAnimHeaderPod hdr{};
        if (!f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr))) return false;
        if (std::memcmp(hdr.magic, "OANM", 4) != 0 || (hdr.version != 1u && hdr.version != 2u) ||
            hdr.numFrames == 0u || hdr.numBones > 56u) {
            return false;
        }
        outMeta.duration = (std::isfinite(hdr.duration) && hdr.duration > 1e-4f) ? hdr.duration : 2.0f;
        outMeta.fps      = (std::isfinite(hdr.fps) && hdr.fps > 1.0f) ? hdr.fps : 30.0f;
        outMeta.frames   = hdr.numFrames;
        outMeta.numBones = hdr.numBones;
        outMeta.looping  = (hdr.flags & 2u) != 0u;
        return true;
    }

    std::string                                   baseDir_;
    std::unordered_map<std::string, std::string>  translations_;
    std::unordered_map<std::string, ActionDef>    actions_;
    std::unordered_map<std::string, std::string>  actionAliasMap_;
    std::unordered_map<std::string, SceneNode>    nodes_;
    std::vector<std::string>                      nodeOrder_;
    std::unordered_map<std::string, AnimClipMeta> animMeta_;
    std::vector<PendingInboundNav>                pendingInboundNavs_;
    std::map<std::string, size_t>                 packPlayableCounts_;
    GraphLoadStats                                loadStats_{};
    size_t                                        playableSceneCount_ = 0;

    static ActionRoleDef parseActionRole(const JsonValue& j) {
        ActionRoleDef r{};
        if (!j.isObject()) return r;
        r.stimulation        = j["stimulation"].asFloat(0.0f);
        r.maxStimulation     = j["maxStimulation"].asFloat(100.0f);
        r.fullStrip          = j["fullStrip"].asBool(false);
        r.moan               = j["moan"].asBool(false);
        r.talk               = j["talk"].asBool(false);
        r.muffled            = j["muffled"].asBool(false);
        r.expressionOverride = strutil::toLower(j["expressionOverride"].asString());

        if (const JsonValue* slots = j.find("strippingSlots"); slots && slots->isArray()) {
            for (const JsonValue& sv : slots->asArray()) {
                const int slot = sv.asInt(-1);
                if (slot >= 0) {
                    r.strippingSlots.push_back(slot);
                    if (slot >= 30 && slot < 62) {
                        r.strippingMask |= (1u << static_cast<uint32_t>(slot - 30));
                    }
                }
            }
        }
        auto readReqs = [&](const char* key) {
            if (const JsonValue* reqs = j.find(key); reqs && reqs->isArray()) {
                for (const JsonValue& rv : reqs->asArray()) {
                    if (rv.isString()) r.requirements.push_back(strutil::toLower(rv.asString()));
                }
            }
        };
        readReqs("requirements");
        readReqs("requierments");  // upstream typo in some OStim JSONs
        return r;
    }

    static std::string inferSoundKind(const ActionDef& ad, const JsonValue& root) {
        // 1. Explicit sound formid from OStim action JSON
        if (const JsonValue* sounds = root.find("sounds"); sounds && sounds->isArray()) {
            for (const JsonValue& sv : sounds->asArray()) {
                const std::string fid = strutil::toLower(sv["sound"]["formid"].asString());
                if (fid == "0xe14") return "thrust";
                if (fid == "0xea5") return "hj";
            }
        }
        // 2. Infer from action id & tags
        auto contains = [&](const std::string& needle) {
            if (ad.id.find(needle) != std::string::npos) return true;
            for (const auto& t : ad.tags) {
                if (t.find(needle) != std::string::npos) return true;
            }
            return false;
        };
        if (contains("spank") || contains("slap")) return "spank";
        if (contains("blowjob") || contains("fellatio") || contains("cunnilingus") ||
            contains("anilingus") || contains("licking") || contains("sucking") || contains("oral")) {
            return "suck";
        }
        if (contains("vaginalsex") || contains("analsex") || contains("intercourse") ||
            contains("penetration") || contains("tribbing") || contains("grinding")) {
            return "thrust";
        }
        if (contains("handjob") || contains("fingering") || contains("masturbation") ||
            contains("boobjob") || contains("footjob") || contains("thighjob") || contains("rubbing")) {
            return "hj";
        }
        return "none";
    }

    void loadTranslations(const std::filesystem::path& dir) {
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file()) continue;
            const std::string ext = strutil::toLower(entry.path().extension().string());
            if (ext != ".txt") continue;

            std::ifstream f(entry.path(), std::ios::binary);
            if (!f.is_open()) continue;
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
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == ';') continue;
                const size_t tab = line.find('\t');
                if (tab == std::string::npos) continue;
                std::string key = strutil::toLower(strutil::trim(line.substr(0, tab)));
                std::string val = line.substr(tab + 1);
                if (!key.empty()) {
                    translations_[std::move(key)] = std::move(val);
                }
            }
        }
    }

    void loadAnimManifest(const std::filesystem::path& animDir) {
        std::error_code ec;
        if (!std::filesystem::exists(animDir, ec)) return;

        // 1. Single fast directory_iterator pass to collect existing *.oanim filenames (ZERO file opens!)
        std::unordered_set<std::string> diskStems;
        diskStems.reserve(16384);
        for (const auto& entry : std::filesystem::directory_iterator(
                 animDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const auto& p = entry.path();
            if (strutil::toLower(p.extension().string()) != ".oanim") continue;
            diskStems.insert(strutil::toLower(p.stem().string()));
        }

        // 2. Trust manifest.json metadata directly for clips present on disk without opening 12,000+ .oanim files
        const auto manifestPath = animDir / "manifest.json";
        if (std::filesystem::exists(manifestPath, ec)) {
            JsonValue root;
            if (loadJsonPathFast(manifestPath, root) && root.isObject()) {
                const JsonValue* anims = root.find("animations");
                if (!anims || !anims->isObject()) anims = root.find("clips");
                if (anims && anims->isObject()) {
                    animMeta_.reserve(anims->size() + 64);
                    for (const auto& kv : anims->asObject()) {
                        std::string stem = strutil::toLower(kv.first);
                        if (diskStems.find(stem) == diskStems.end()) {
                            ++loadStats_.missingManifestClips;
                            continue;
                        }
                        AnimClipMeta meta{};
                        meta.duration = kv.second["duration"].asFloat(2.0f);
                        meta.fps      = kv.second["fps"].asFloat(30.0f);
                        meta.frames   = kv.second.has("numFrames")
                                            ? kv.second["numFrames"].asUInt32(0u)
                                            : kv.second["frames"].asUInt32(0u);
                        meta.numBones = static_cast<uint16_t>(
                            std::clamp(kv.second["numBones"].asInt(0), 0, 65535));
                        meta.looping  = kv.second["looping"].asBool(true);
                        if (const JsonValue* anns = kv.second.find("annotations"); anns && anns->isArray()) {
                            meta.annotations.reserve(anns->size());
                            for (const JsonValue& av : anns->asArray()) {
                                AnimAnnotationMeta am{};
                                am.time = av["time"].asFloat(0.0f);
                                am.text = av["text"].asString();
                                if (!am.text.empty()) meta.annotations.push_back(std::move(am));
                            }
                        }
                        animMeta_.emplace(std::move(stem), std::move(meta));
                        ++loadStats_.manifestClips;
                    }
                }
            }
        }

        // 3. Only inspect 48-byte .oanim headers on disk for clips NOT listed in manifest.json
        if (animMeta_.size() < diskStems.size()) {
            animMeta_.reserve(diskStems.size());
        }
        for (const std::string& stem : diskStems) {
            if (animMeta_.find(stem) != animMeta_.end()) continue;
            AnimClipMeta meta{};
            if (readOAnimHeaderMeta(animDir / (stem + ".oanim"), meta)) {
                animMeta_.emplace(stem, std::move(meta));
                ++loadStats_.diskOnlyClips;
            }
        }
    }

    void loadActions(const std::filesystem::path& dir) {
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(
                 dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (strutil::toLower(entry.path().extension().string()) != ".json") continue;

            JsonValue root;
            if (!loadJsonPathFast(entry.path(), root) || !root.isObject()) continue;

            ActionDef ad{};
            ad.id = strutil::toLower(entry.path().stem().string());
            if (const JsonValue* aliases = root.find("aliases"); aliases && aliases->isArray()) {
                for (const JsonValue& av : aliases->asArray()) {
                    if (av.isString()) {
                        const std::string al = strutil::toLower(av.asString());
                        ad.aliases.push_back(al);
                        actionAliasMap_[al] = ad.id;
                    }
                }
            }
            ad.actor     = parseActionRole(root["actor"]);
            ad.target    = parseActionRole(root["target"]);
            ad.performer = parseActionRole(root["performer"]);

            if (const JsonValue* tags = root.find("tags"); tags && tags->isArray()) {
                for (const JsonValue& tv : tags->asArray()) {
                    if (tv.isString()) ad.tags.push_back(strutil::toLower(tv.asString()));
                }
            }
            if (const JsonValue* peak = root.find("peak"); peak && peak->isObject()) {
                ad.peakActorBone  = (*peak)["actorBone"].asString();
                ad.peakTargetBone = (*peak)["targetBone"].asString();
            }
            ad.soundKind = inferSoundKind(ad, root);
            actions_[ad.id] = std::move(ad);
        }
    }

    void loadScenes(const std::filesystem::path& dir) {
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec)) return;

        nodes_.reserve(8192);
        nodeOrder_.reserve(8192);

        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const auto& p = entry.path();
            if (strutil::toLower(p.extension().string()) != ".json") continue;

            JsonValue root;
            if (!loadJsonPathFast(p, root) || !root.isObject()) continue;

            const std::string stemRaw = p.stem().string();
            SceneNode node{};
            node.id                = strutil::toLower(stemRaw);
            node.fileStem          = stemRaw;
            node.rawName           = root["name"].asString(stemRaw);
            node.displayName       = translate(node.rawName);
            node.modpack           = strutil::trim(root["modpack"].asString());
            if (node.modpack.empty()) node.modpack = "OStim";
            node.lengthSec         = std::max(0.1f, root["length"].asFloat(2.0f));
            node.defaultSpeed      = root["defaultSpeed"].asInt(0);
            node.destination       = strutil::toLower(root["destination"].asString());
            node.origin            = strutil::toLower(root["origin"].asString());
            node.isTransition      = !node.destination.empty() || root["isTransition"].asBool(false);
            node.noRandomSelection = root["noRandomSelection"].asBool(false);
            node.furnitureType     = strutil::canonicalFurniture(root["furniture"].asString());
            node.scaleOffsetWithFurniture = root["scaleOffsetWithFurniture"].asBool(false);

            if (const JsonValue* off = root.find("offset"); off && off->isObject()) {
                node.offset.x   = (*off)["x"].asFloat(0.0f) * strutil::kSkyrimToMeters;
                node.offset.y   = (*off)["y"].asFloat(0.0f) * strutil::kSkyrimToMeters;
                node.offset.z   = (*off)["z"].asFloat(0.0f) * strutil::kSkyrimToMeters;
                node.offset.rot = off->has("r") ? (*off)["r"].asFloat(0.0f) : (*off)["rot"].asFloat(0.0f);
            }

            if (const JsonValue* speeds = root.find("speeds"); speeds && speeds->isArray()) {
                for (const JsonValue& sv : speeds->asArray()) {
                    if (!sv.isObject()) continue;
                    SpeedEntry se{};
                    se.anim          = sv["animation"].asString();
                    se.playbackSpeed = sv["playbackSpeed"].asFloat(1.0f);
                    se.displaySpeed  = sv["displaySpeed"].asFloat(se.playbackSpeed);
                    if (!se.anim.empty()) node.speeds.push_back(std::move(se));
                }
            }
            if (!node.speeds.empty()) {
                node.defaultSpeed = std::clamp(node.defaultSpeed, 0, static_cast<int>(node.speeds.size()) - 1);
            } else {
                node.defaultSpeed = 0;
            }

            if (const JsonValue* tags = root.find("tags"); tags && tags->isArray()) {
                for (const JsonValue& tv : tags->asArray()) {
                    if (tv.isString()) node.tags.push_back(strutil::toLower(tv.asString()));
                }
            }

            // Top-level autoTransitions (if present)
            if (const JsonValue* at = root.find("autoTransitions"); at && at->isObject()) {
                for (const auto& kv : at->asObject()) {
                    if (kv.second.isString()) {
                        node.autoTransitions[strutil::toLower(kv.first)] = strutil::toLower(kv.second.asString());
                    }
                }
            }

            if (const JsonValue* actors = root.find("actors"); actors && actors->isArray()) {
                int slotIdx = 0;
                for (const JsonValue& av : actors->asArray()) {
                    SceneActorDef a{};
                    if (av.isObject()) {
                        a.intendedSex        = strutil::toLower(av["intendedSex"].asString());
                        a.scale              = av["scale"].asFloat(1.0f);
                        if (const JsonValue* aoff = av.find("offset"); aoff && aoff->isObject()) {
                            a.offset.x   = (*aoff)["x"].asFloat(0.0f) * strutil::kSkyrimToMeters;
                            a.offset.y   = (*aoff)["y"].asFloat(0.0f) * strutil::kSkyrimToMeters;
                            a.offset.z   = (*aoff)["z"].asFloat(0.0f) * strutil::kSkyrimToMeters;
                            a.offset.rot = aoff->has("r") ? (*aoff)["r"].asFloat(0.0f) : (*aoff)["rot"].asFloat(0.0f);
                        }
                        a.sosBend            = av.has("sosBend") ? av["sosBend"].asInt(0)
                                             : (av.has("tngBend") ? av["tngBend"].asInt(0) : 0);
                        a.feetOnGround       = av["feetOnGround"].asBool(false);
                        a.animationIndex     = av.has("animationIndex") ? av["animationIndex"].asInt(slotIdx) : -1;
                        a.singleSpeed        = av["singleSpeed"].asBool(false);
                        a.noStrip            = av["noStrip"].asBool(false);
                        a.moan               = av["moan"].asBool(false);
                        a.talk               = av["talk"].asBool(false);
                        a.muffled            = av["muffled"].asBool(false);
                        a.expressionOverride = strutil::toLower(
                            av.has("expressionOverride") ? av["expressionOverride"].asString()
                                                         : av["expressionAction"].asString());
                        a.expressionAction = av["expressionAction"].asInt(-1);
                        a.lookUp    = av["lookUp"].asFloat(0.0f);
                        a.lookDown  = av["lookDown"].asFloat(0.0f);
                        a.lookLeft  = av["lookLeft"].asFloat(0.0f);
                        a.lookRight = av["lookRight"].asFloat(0.0f);

                        if (const JsonValue* atags = av.find("tags"); atags && atags->isArray()) {
                            for (const JsonValue& tv : atags->asArray()) {
                                if (tv.isString()) a.tags.push_back(strutil::toLower(tv.asString()));
                            }
                        }
                        if (const JsonValue* aat = av.find("autoTransitions"); aat && aat->isObject()) {
                            for (const auto& kv : aat->asObject()) {
                                if (kv.second.isString()) {
                                    const std::string k = strutil::toLower(kv.first);
                                    const std::string v = strutil::toLower(kv.second.asString());
                                    a.autoTransitions[k] = v;
                                    // Also expose on SceneNode::autoTransitions (both key_slot and first key)
                                    node.autoTransitions[k + "_" + std::to_string(slotIdx)] = v;
                                    if (node.autoTransitions.find(k) == node.autoTransitions.end()) {
                                        node.autoTransitions[k] = v;
                                    }
                                }
                            }
                        }
                    }
                    node.actors.push_back(std::move(a));
                    ++slotIdx;
                }
            }

            if (const JsonValue* acts = root.find("actions"); acts && acts->isArray()) {
                for (const JsonValue& acv : acts->asArray()) {
                    if (!acv.isObject()) continue;
                    SceneActionRef ref{};
                    ref.type      = strutil::toLower(acv["type"].asString());
                    ref.actor     = acv["actor"].asInt(0);
                    ref.target    = acv.has("target") ? acv["target"].asInt(ref.actor) : ref.actor;
                    ref.performer = acv.has("performer") ? acv["performer"].asInt(ref.actor) : ref.actor;
                    if (!ref.type.empty()) node.actions.push_back(std::move(ref));
                }
            }

            if (const JsonValue* navs = root.find("navigations"); navs && navs->isArray()) {
                for (const JsonValue& nv : navs->asArray()) {
                    if (!nv.isObject()) continue;
                    const std::string dst = strutil::toLower(nv["destination"].asString());
                    const std::string org = strutil::toLower(nv["origin"].asString());
                    NavOption opt{};
                    opt.descriptionKey = nv["description"].asString();
                    opt.description    = translate(opt.descriptionKey);
                    opt.icon           = nv["icon"].asString();
                    opt.priority       = nv["priority"].asInt(0);

                    if (!dst.empty()) {
                        opt.rawDestination = dst;
                        opt.destination    = dst;
                        node.navigations.push_back(std::move(opt));
                    } else if (!org.empty()) {
                        // Inbound navigation declared by external animation packs (origin -> this node)
                        opt.rawDestination = node.id;
                        opt.destination    = node.id;
                        pendingInboundNavs_.push_back(PendingInboundNav{org, std::move(opt)});
                    }
                }
            }

            const std::string idCopy = node.id;
            if (nodes_.find(idCopy) == nodes_.end()) {
                nodeOrder_.push_back(idCopy);
            }
            nodes_[idCopy] = std::move(node);
        }

        std::sort(nodeOrder_.begin(), nodeOrder_.end());
    }

    void linkGraph() {
        // O(1) dedup index built lazily only for origin nodes that receive inbound/transition links
        std::unordered_map<std::string, std::unordered_set<std::string>> originNavSeen;
        auto addNavIfMissing = [&](SceneNode& orig, NavOption&& opt, const std::string& altDestKey) {
            auto& seenSet = originNavSeen[orig.id];
            if (seenSet.empty() && !orig.navigations.empty()) {
                seenSet.reserve(orig.navigations.size() * 2 + 4);
                for (const auto& nv : orig.navigations) {
                    if (!nv.rawDestination.empty()) seenSet.insert(nv.rawDestination);
                    if (!nv.destination.empty())    seenSet.insert(nv.destination);
                }
            }
            if (seenSet.count(opt.rawDestination) != 0) return;
            if (!altDestKey.empty() && seenSet.count(altDestKey) != 0) return;
            seenSet.insert(opt.rawDestination);
            if (!altDestKey.empty()) seenSet.insert(altDestKey);
            orig.navigations.push_back(std::move(opt));
        };

        // 1a. Apply inbound "origin" navigations from external pack hub/scene JSONs (O(1) per edge)
        for (PendingInboundNav& pnav : pendingInboundNavs_) {
            auto itOrig = nodes_.find(pnav.originId);
            if (itOrig == nodes_.end()) continue;
            addNavIfMissing(itOrig->second, std::move(pnav.opt), "");
        }
        pendingInboundNavs_.clear();
        pendingInboundNavs_.shrink_to_fit();

        // 1b. Add origin -> transition links for transition nodes declaring an explicit "origin"
        for (const std::string& id : nodeOrder_) {
            const SceneNode& tr = nodes_.at(id);
            if (!tr.isTransition || tr.origin.empty()) continue;
            auto itOrig = nodes_.find(tr.origin);
            if (itOrig == nodes_.end()) continue;
            NavOption opt{};
            opt.rawDestination = tr.id;
            opt.destination    = tr.id;
            opt.descriptionKey = tr.rawName;
            opt.description    = tr.displayName;
            addNavIfMissing(itOrig->second, std::move(opt), tr.destination);
        }

        // 2. Compute hasAnimation per node from animMeta_ (every actor at defaultSpeed must exist)
        //    and tally playable non-transition scenes per modpack in a single O(N) pass.
        playableSceneCount_ = 0;
        packPlayableCounts_.clear();
        for (const std::string& id : nodeOrder_) {
            SceneNode& n = nodes_.at(id);
            if (n.speeds.empty() || n.actors.empty()) {
                n.hasAnimation = false;
                continue;
            }
            bool ok = true;
            if (!animMeta_.empty()) {
                for (int slot = 0; slot < n.actorCount(); ++slot) {
                    const std::string stem = animFileFor(n, n.defaultSpeed, slot);
                    if (stem.empty() || animMeta_.find(stem) == animMeta_.end()) {
                        ok = false;
                        break;
                    }
                }
            }
            n.hasAnimation = ok;
            if (ok && !n.isTransition) {
                ++playableSceneCount_;
                ++packPlayableCounts_[n.modpack.empty() ? std::string("OStim") : n.modpack];
            }
        }

        // 3. Resolve isTransition chains in every NavOption::routeNodes & sort by priority (zero per-edge hash allocs)
        for (const std::string& id : nodeOrder_) {
            SceneNode& n = nodes_.at(id);
            for (NavOption& opt : n.navigations) {
                opt.routeNodes.clear();
                std::string cur = opt.rawDestination;
                while (!cur.empty() && opt.routeNodes.size() < 8) {
                    if (std::find(opt.routeNodes.begin(), opt.routeNodes.end(), cur) != opt.routeNodes.end()) {
                        break;
                    }
                    opt.routeNodes.push_back(cur);
                    auto it = nodes_.find(cur);
                    if (it == nodes_.end()) break;
                    if (it->second.isTransition && !it->second.destination.empty()) {
                        cur = it->second.destination;
                    } else {
                        break;
                    }
                }
                if (!opt.routeNodes.empty()) {
                    opt.destination = opt.routeNodes.back();
                }
                if (opt.description.empty()) {
                    auto itDst = nodes_.find(opt.destination);
                    if (itDst != nodes_.end()) {
                        opt.description = itDst->second.displayName;
                    } else {
                        opt.description = opt.destination;
                    }
                }
            }

            std::stable_sort(n.navigations.begin(), n.navigations.end(),
                             [](const NavOption& a, const NavOption& b) {
                                 return a.priority < b.priority;
                             });
        }

        // 4. Linear "Next" sequences (scene order for the SEARCH_MENU stage filter)
        linkSequences();
    }

    // "Next" / "Next(climax)" navigation or a next / arrow_right icon.
    static bool isForwardNav(const NavOption& nav) {
        std::string d;
        d.reserve(nav.descriptionKey.size());
        for (const char ch : nav.descriptionKey) {
            if (ch != ' ') d.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        if (d == "next" || d == "next(climax)") return true;
        const size_t slash = nav.icon.find_last_of('/');
        const std::string icon = strutil::toLower(slash == std::string::npos ? nav.icon : nav.icon.substr(slash + 1));
        return icon == "next" || icon == "arrow_right";
    }

    // Orders scenes along their forward navigations. Only strict one-to-one links count (a scene with one forward
    // target that no other scene also leads to), so branching or merging graphs stay unordered; every chain is
    // walked from its first scene (the one no forward link leads to), which also makes cycles impossible.
    void linkSequences() {
        auto playable = [](const SceneNode& n) { return n.hasAnimation && !n.isTransition && !n.actors.empty(); };
        std::unordered_map<std::string, std::string> next;   // scene -> its only forward target
        for (const std::string& id : nodeOrder_) {
            SceneNode& n = nodes_.at(id);
            n.seqHead.clear();
            n.seqNext.clear();
            n.seqPos = 0;
            n.seqLen = 0;
            if (!playable(n)) continue;
            const std::string* target = nullptr;
            bool branching = false;
            for (const NavOption& nav : n.navigations) {
                if (nav.destination.empty() || nav.destination == n.id || !isForwardNav(nav)) continue;
                auto it = nodes_.find(nav.destination);
                if (it == nodes_.end() || !playable(it->second)) continue;
                if (target == nullptr) {
                    target = &nav.destination;
                } else if (*target != nav.destination) {
                    branching = true;
                }
            }
            if (target != nullptr && !branching) next.emplace(n.id, *target);
        }

        std::unordered_map<std::string, int> inDeg;
        inDeg.reserve(next.size() * 2 + 4);
        for (const auto& kv : next) ++inDeg[kv.second];
        auto follow = [&](const std::string& from) -> const std::string* {
            auto it = next.find(from);
            if (it == next.end()) return nullptr;
            auto d = inDeg.find(it->second);
            return (d != inDeg.end() && d->second == 1) ? &it->second : nullptr;
        };

        loadStats_.sequences       = 0;
        loadStats_.sequencedScenes = 0;
        std::vector<std::string> chain;
        for (const std::string& id : nodeOrder_) {
            auto d = inDeg.find(id);
            if (d != inDeg.end() && d->second == 1) continue;  // has a predecessor: not a first scene
            if (follow(id) == nullptr) continue;
            chain.clear();
            for (const std::string* cur = &id; cur != nullptr && chain.size() < 256; cur = follow(*cur)) {
                chain.push_back(*cur);
            }
            const int len = static_cast<int>(chain.size());
            if (len < 2) continue;
            for (int i = 0; i < len; ++i) {
                SceneNode& m = nodes_.at(chain[static_cast<size_t>(i)]);
                m.seqHead = id;
                m.seqNext = (i + 1 < len) ? chain[static_cast<size_t>(i + 1)] : std::string();
                m.seqPos  = i + 1;
                m.seqLen  = len;
            }
            ++loadStats_.sequences;
            loadStats_.sequencedScenes += static_cast<size_t>(len);
        }
    }
};

}  // namespace ostim
