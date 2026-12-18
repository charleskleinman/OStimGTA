// src/facial_expressions.h — OStim facial expressions (data\facial expressions\*.json) for the GTA FaceEngine.
//
// Semantics follow OStimNG (Trait/TraitTable.cpp, Core/ThreadActor/ThreadActorExpression.cpp, Graph/Node.cpp):
//  - a file is bound to "sets", "events", "actionActors" and "actionTargets" and has a female and a male variant;
//  - three layers, each re-picked at random: override (set) > event > underlying (action, else the "default" set);
//  - a layer only owns the slots it defines: emotion, phonemes, eyelids, eyebrows, eyeballs;
//  - value = base + rand(0..variance) + speedMultiplier*speed + excitementMultiplier*excitement, clamped to 0..100;
//    it is rolled once per pick and then held, not re-rolled every frame.
// The result is a face_driver::ExprLayer that facial_engine.h blends over its procedural moods.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "facial_engine.h"
#include "json_mini.h"
#include "ostim_graph.h"

namespace ostim {
namespace face_expr {

using face_driver::ExprLayer;
using face_driver::FacePose;

static constexpr int kNumPhonemes  = 16;
static constexpr int kNumModifiers = 14;
static constexpr int kNumEmotions  = 17;
static constexpr int kNumChannels  = kNumPhonemes + kNumModifiers + kNumEmotions;

enum class Kind : uint8_t { Phoneme, Modifier, Emotion };
enum Slot : uint8_t { kEmotion, kMouth, kLid, kBrow, kBall, kNumSlots };

static constexpr int channelIndex(Kind kind, int type) {
    return (kind == Kind::Phoneme) ? type : (kind == Kind::Modifier) ? kNumPhonemes + type : kNumPhonemes + kNumModifiers + type;
}

// ============================================================================
//  Skyrim FaceGen -> GTA facial channels, each row = contribution at 100% strength
//  (FacePose fields expand into FaceEngine DOFs in FacePose::fillScalars; jaw_y and eye_lid are negative = open / closed)
//
//  The mod's faces must read as pleasure, never pain: fear/sad/anger/disgust therefore become mild brow and lip
//  accents instead of Skyrim's full grimaces, and clampFace() caps furrow, nose and jaw afterwards.
// ============================================================================
struct MapRow {
    Kind        kind;
    uint8_t     type;
    const char* name;
    Slot        slot;
    FacePose    pose{};
    float       eyePitch = 0.0f;  // +up
    float       eyeYaw   = 0.0f;  // +left
};

inline const MapRow kMap[] = {
    // ---- Phonemes: mouth ----
    {Kind::Phoneme,   0, "Aah",    kMouth, {.jaw_y = -0.45f, .upper_lip_part = 0.25f, .lower_lip_part = 0.30f, .mouth_shape_a = 0.10f, .mouth_shape_b = 0.08f}},
    {Kind::Phoneme,   1, "BigAah", kMouth, {.jaw_y = -0.70f, .mouth_stretch_l = 0.10f, .mouth_stretch_r = 0.10f, .upper_lip_part = 0.35f, .lower_lip_part = 0.40f, .mouth_shape_a = 0.15f, .mouth_shape_b = 0.12f}},
    {Kind::Phoneme,   2, "BMP",    kMouth, {.lip_push = 0.05f, .lip_seal = 0.55f}},
    {Kind::Phoneme,   3, "ChJSh",  kMouth, {.jaw_y = -0.10f, .lip_funnel = 0.35f, .upper_lip_part = 0.15f, .lower_lip_part = 0.15f}},
    {Kind::Phoneme,   4, "DST",    kMouth, {.jaw_y = -0.06f, .mouth_stretch_l = 0.12f, .mouth_stretch_r = 0.12f, .upper_lip_part = 0.18f, .lower_lip_part = 0.22f}},
    {Kind::Phoneme,   5, "Eee",    kMouth, {.jaw_y = -0.08f, .lip_smile = 0.12f, .mouth_stretch_l = 0.35f, .mouth_stretch_r = 0.35f, .upper_lip_part = 0.20f, .lower_lip_part = 0.25f}},
    {Kind::Phoneme,   6, "Eh",     kMouth, {.jaw_y = -0.22f, .mouth_stretch_l = 0.15f, .mouth_stretch_r = 0.15f, .upper_lip_part = 0.20f, .lower_lip_part = 0.22f}},
    {Kind::Phoneme,   7, "FV",     kMouth, {.jaw_y = -0.04f, .upper_lip_part = 0.10f, .lip_bite = 0.30f}},
    {Kind::Phoneme,   8, "I",      kMouth, {.jaw_y = -0.16f, .mouth_stretch_l = 0.20f, .mouth_stretch_r = 0.20f, .upper_lip_part = 0.18f, .lower_lip_part = 0.20f}},
    {Kind::Phoneme,   9, "K",      kMouth, {.jaw_y = -0.18f, .upper_lip_part = 0.15f, .lower_lip_part = 0.18f}},
    {Kind::Phoneme,  10, "N",      kMouth, {.jaw_y = -0.08f, .upper_lip_part = 0.12f, .lower_lip_part = 0.12f}},
    {Kind::Phoneme,  11, "Oh",     kMouth, {.jaw_y = -0.38f, .lip_funnel = 0.35f, .upper_lip_part = 0.12f, .lower_lip_part = 0.15f, .mouth_shape_b = 0.12f}},
    {Kind::Phoneme,  12, "OohQ",   kMouth, {.jaw_y = -0.10f, .lip_funnel = 0.40f, .lip_push = 0.25f, .lip_pucker = 0.25f}},
    {Kind::Phoneme,  13, "R",      kMouth, {.jaw_y = -0.10f, .lip_funnel = 0.25f, .lip_push = 0.10f}},
    // OStimNG's update loop stops at phoneme 13, so in Skyrim the next two were authored but never shown
    {Kind::Phoneme,  14, "Th",     kMouth, {.jaw_y = -0.14f, .upper_lip_part = 0.15f, .lower_lip_part = 0.20f}},
    {Kind::Phoneme,  15, "W",      kMouth, {.jaw_y = -0.03f, .lip_funnel = 0.35f, .lip_push = 0.20f, .lip_pucker = 0.30f}},

    // ---- Modifiers: eyes and brows (GTA channels drive both sides, so each Skyrim side gives half) ----
    {Kind::Modifier,  0, "BlinkLeft",     kLid,  {.eye_lid = -0.50f}},
    {Kind::Modifier,  1, "BlinkRight",    kLid,  {.eye_lid = -0.50f}},
    {Kind::Modifier,  2, "BrowDownLeft",  kBrow, {.brow_inner = -0.08f, .brow_furrow = 0.15f}},
    {Kind::Modifier,  3, "BrowDownRight", kBrow, {.brow_inner = -0.08f, .brow_furrow = 0.15f}},
    {Kind::Modifier,  4, "BrowInLeft",    kBrow, {.brow_inner = 0.05f, .brow_furrow = 0.12f}},
    {Kind::Modifier,  5, "BrowInRight",   kBrow, {.brow_inner = 0.05f, .brow_furrow = 0.12f}},
    {Kind::Modifier,  6, "BrowUpLeft",    kBrow, {.brow_inner = 0.30f}},
    {Kind::Modifier,  7, "BrowUpRight",   kBrow, {.brow_inner = 0.30f}},
    {Kind::Modifier,  8, "LookDown",      kBall, {}, -0.80f, 0.0f},
    {Kind::Modifier,  9, "LookLeft",      kBall, {}, 0.0f, 0.80f},
    {Kind::Modifier, 10, "LookRight",     kBall, {}, 0.0f, -0.80f},
    {Kind::Modifier, 11, "LookUp",        kBall, {}, 0.80f, 0.0f},
    {Kind::Modifier, 12, "SquintLeft",    kLid,  {.eye_lid = -0.10f, .eye_squint = 0.30f}},
    {Kind::Modifier, 13, "SquintRight",   kLid,  {.eye_lid = -0.10f, .eye_squint = 0.30f}},

    // ---- Emotions: 0-6 dialogue, 7-14 mood, 15-16 combat variants ----
    {Kind::Emotion,   0, "DialogueAnger",    kEmotion, {.eye_squint = 0.15f, .brow_inner = -0.05f, .brow_furrow = 0.22f, .nose_tension = 0.06f}},
    {Kind::Emotion,   1, "DialogueFear",     kEmotion, {.jaw_y = -0.06f, .brow_inner = 0.32f, .upper_lip_part = 0.08f, .lower_lip_part = 0.08f}},
    {Kind::Emotion,   2, "DialogueHappy",    kEmotion, {.eye_squint = 0.10f, .cheek_lift = 0.35f, .lip_smile = 0.50f, .mouth_stretch_l = 0.10f, .mouth_stretch_r = 0.10f}},
    {Kind::Emotion,   3, "DialogueSad",      kEmotion, {.brow_inner = 0.30f, .lip_funnel = 0.04f}},
    {Kind::Emotion,   4, "DialogueSurprise", kEmotion, {.jaw_y = -0.12f, .brow_inner = 0.42f, .upper_lip_part = 0.08f, .lower_lip_part = 0.08f}},
    {Kind::Emotion,   5, "DialoguePuzzled",  kEmotion, {.brow_inner = 0.15f, .brow_furrow = 0.10f, .lip_pucker = 0.06f}},
    {Kind::Emotion,   6, "DialogueDisgust",  kEmotion, {.eye_squint = 0.15f, .brow_furrow = 0.06f, .nose_tension = 0.10f, .upper_lip_part = 0.10f}},
    {Kind::Emotion,   7, "MoodNeutral",      kEmotion, {}},
    {Kind::Emotion,   8, "MoodAnger",        kEmotion, {.eye_squint = 0.15f, .brow_inner = -0.05f, .brow_furrow = 0.22f, .nose_tension = 0.06f}},
    {Kind::Emotion,   9, "MoodFear",         kEmotion, {.jaw_y = -0.06f, .brow_inner = 0.32f, .upper_lip_part = 0.08f, .lower_lip_part = 0.08f}},
    {Kind::Emotion,  10, "MoodHappy",        kEmotion, {.eye_squint = 0.10f, .cheek_lift = 0.35f, .lip_smile = 0.50f, .mouth_stretch_l = 0.10f, .mouth_stretch_r = 0.10f}},
    {Kind::Emotion,  11, "MoodSad",          kEmotion, {.brow_inner = 0.30f, .lip_funnel = 0.04f}},
    {Kind::Emotion,  12, "MoodSurprise",     kEmotion, {.jaw_y = -0.12f, .brow_inner = 0.42f, .upper_lip_part = 0.08f, .lower_lip_part = 0.08f}},
    {Kind::Emotion,  13, "MoodPuzzled",      kEmotion, {.brow_inner = 0.15f, .brow_furrow = 0.10f, .lip_pucker = 0.06f}},
    {Kind::Emotion,  14, "MoodDisgust",      kEmotion, {.eye_squint = 0.15f, .brow_furrow = 0.06f, .nose_tension = 0.10f, .upper_lip_part = 0.10f}},
    {Kind::Emotion,  15, "CombatAnger",      kEmotion, {.eye_squint = 0.15f, .brow_inner = -0.05f, .brow_furrow = 0.22f, .nose_tension = 0.06f}},
    {Kind::Emotion,  16, "CombatShout",      kEmotion, {.jaw_y = -0.35f, .upper_lip_part = 0.18f, .lower_lip_part = 0.18f}},
};
static_assert(sizeof(kMap) / sizeof(kMap[0]) == kNumChannels, "one row per phoneme, modifier and emotion, in channel order");

// Caps never exceed what the author's own Climax mood reaches; furrow and nose stay well below it.
inline void clampFace(FacePose& p) {
    p.jaw_y           = std::clamp(p.jaw_y,           -0.64f, 0.0f);
    p.eye_lid         = std::clamp(p.eye_lid,         -1.0f,  0.0f);
    p.eye_squint      = std::clamp(p.eye_squint,       0.0f,  0.58f);
    p.brow_inner      = std::clamp(p.brow_inner,      -0.15f, 0.60f);
    p.brow_furrow     = std::clamp(p.brow_furrow,      0.0f,  0.28f);
    p.cheek_lift      = std::clamp(p.cheek_lift,       0.0f,  0.50f);
    p.nose_tension    = std::clamp(p.nose_tension,     0.0f,  0.15f);
    p.lip_funnel      = std::clamp(p.lip_funnel,       0.0f,  0.60f);
    p.lip_push        = std::clamp(p.lip_push,         0.0f,  0.40f);
    p.lip_pucker      = std::clamp(p.lip_pucker,       0.0f,  0.40f);
    p.lip_smile       = std::clamp(p.lip_smile,        0.0f,  0.60f);
    p.mouth_stretch_l = std::clamp(p.mouth_stretch_l,  0.0f,  0.40f);
    p.mouth_stretch_r = std::clamp(p.mouth_stretch_r,  0.0f,  0.40f);
    p.upper_lip_part  = std::clamp(p.upper_lip_part,   0.0f,  0.48f);
    p.lower_lip_part  = std::clamp(p.lower_lip_part,   0.0f,  0.42f);
    p.mouth_shape_a   = std::clamp(p.mouth_shape_a,    0.0f,  0.28f);
    p.mouth_shape_b   = std::clamp(p.mouth_shape_b,    0.0f,  0.28f);
    p.lip_bite        = std::clamp(p.lip_bite,         0.0f,  0.35f);
    p.lip_seal        = std::clamp(p.lip_seal,         0.0f,  0.72f);
}

// channels: Skyrim strengths 0..100 in channelIndex() order
inline void mapChannels(const std::array<float, kNumChannels>& channels, ExprLayer& out) {
    using PoseArray = std::array<float, sizeof(FacePose) / sizeof(float)>;
    static_assert(std::is_trivially_copyable_v<FacePose> && sizeof(FacePose) == 19 * sizeof(float));
    PoseArray sum{};
    float pitch = 0.0f, yaw = 0.0f;
    for (int c = 0; c < kNumChannels; ++c) {
        const float w = channels[c] * 0.01f;
        if (w <= 0.0f) continue;
        const PoseArray row = std::bit_cast<PoseArray>(kMap[c].pose);
        for (size_t i = 0; i < row.size(); ++i) sum[i] += row[i] * w;
        pitch += kMap[c].eyePitch * w;
        yaw   += kMap[c].eyeYaw * w;
    }
    out.pose = std::bit_cast<FacePose>(sum);
    clampFace(out.pose);
    out.eyePitch = std::clamp(pitch, -0.8f, 0.8f);
    out.eyeYaw   = std::clamp(yaw,   -0.8f, 0.8f);
}

// ============================================================================
//  File model
// ============================================================================
struct FaceValue {
    int   channel              = 0;
    float baseValue            = 0.0f;  // 0..100
    float variance             = 0.0f;
    float speedMultiplier      = 0.0f;
    float excitementMultiplier = 0.0f;
    float delay                = 0.0f;  // seconds
    float delayVariance        = 0.0f;
};

struct GenderExpression {
    float                  duration = 0.5f;  // seconds, event layer only
    std::vector<FaceValue> values;
    bool                   owns[kNumSlots] = {};
    bool                   tongue          = false;  // phonemeObjects contains "tongue"
};

struct Expression {
    std::string      name;  // lowercase file stem
    GenderExpression female;
    GenderExpression male;

    const GenderExpression& forSex(bool isFemale) const { return isFemale ? female : male; }
};

using ExprList = std::vector<const Expression*>;

class Library {
public:
    struct Stats {
        int files   = 0;
        int parsed  = 0;
        int skipped = 0;
    };

    // aliasOf maps an action name to its canonical id (OStim resolves aliases both here and in scenes).
    template <typename AliasFn, typename LogFn>
    void load(const std::string& dir, AliasFn&& aliasOf, LogFn&& log) {
        expressions_.clear();
        sets_.clear();
        events_.clear();
        actors_.clear();
        targets_.clear();
        families_.clear();
        stats_ = Stats{};

        std::vector<std::filesystem::path> files;
        std::error_code ec;
        std::filesystem::directory_iterator it(json_detail::utf8Path(dir), std::filesystem::directory_options::skip_permission_denied, ec);
        for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            std::error_code fec;
            if (it->is_regular_file(fec) && strutil::toLower(utf8(it->path().extension())) == ".json") files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        stats_.files = static_cast<int>(files.size());

        for (const auto& path : files) {
            const std::string file = utf8(path.filename());
            std::string err;
            try {
                JsonValue root;
                if (loadJsonFile(utf8(path), root, &err)) {
                    auto ex  = std::make_unique<Expression>();
                    ex->name = strutil::toLower(utf8(path.stem()));
                    if (parseFile(root, *ex, err)) {
                        const Expression* p = ex.get();
                        bind(root["sets"],          sets_,    p, [](const std::string& s) { return s; });
                        bind(root["events"],        events_,  p, [](const std::string& s) { return s; });
                        bind(root["actionActors"],  actors_,  p, aliasOf);
                        bind(root["actionTargets"], targets_, p, aliasOf);
                        add(families_, familyOf(ex->name), p);
                        expressions_.push_back(std::move(ex));
                        ++stats_.parsed;
                        continue;
                    }
                }
            } catch (const std::exception& e) {
                err = e.what();
            }
            ++stats_.skipped;
            log("WARN: facial expression '" + file + "' skipped: " + err);
        }
        log("Facial expressions: files=" + std::to_string(stats_.files) + " parsed=" + std::to_string(stats_.parsed) +
            " skipped=" + std::to_string(stats_.skipped) + " sets=" + std::to_string(sets_.size()) +
            " events=" + std::to_string(events_.size()) + " actionActors=" + std::to_string(actors_.size()) +
            " actionTargets=" + std::to_string(targets_.size()));
    }

    bool         empty() const { return expressions_.empty(); }
    const Stats& stats() const { return stats_; }
    const std::vector<std::unique_ptr<Expression>>& all() const { return expressions_; }

    // All lookups return nullptr when nothing matches.
    const ExprList* forSet(const std::string& n) const { return find(sets_, n); }
    const ExprList* forEvent(const std::string& n) const { return find(events_, n); }
    const ExprList* forActionActor(const std::string& n) const { return find(actors_, n); }
    const ExprList* forActionTarget(const std::string& n) const { return find(targets_, n); }
    // Numbered files share a family: penetrated1, penetrated12, ... -> "penetrated"
    const ExprList* forFamily(const std::string& n) const { return find(families_, n); }

    // Node::getFacialExpressions: expressionAction first, then all actions top to bottom, target role before actor role.
    // fallbackName is the thread's own action archetype ("penetrated", "kissing", ...); the last resort is the "default" set.
    template <typename FindActionFn>
    const ExprList* underlyingFor(const SceneNode* node, int position, const std::string& fallbackName, FindActionFn&& findAction) const {
        if (node) {
            auto tryAction = [&](const SceneActionRef& ref) -> const ExprList* {
                if (ref.target != position && ref.actor != position) return nullptr;
                const ActionDef*  ad = findAction(ref.type);
                const std::string id = ad ? ad->id : ref.type;
                const ExprList*   r  = (ref.target == position) ? forActionTarget(id) : nullptr;
                if (!r && ref.actor == position) r = forActionActor(id);
                return r;
            };
            if (position >= 0 && position < static_cast<int>(node->actors.size())) {
                const int ea = node->actors[static_cast<size_t>(position)].expressionAction;
                if (ea >= 0 && ea < static_cast<int>(node->actions.size())) {
                    if (const ExprList* r = tryAction(node->actions[static_cast<size_t>(ea)])) return r;
                }
            }
            for (const SceneActionRef& ref : node->actions) {
                if (const ExprList* r = tryAction(ref)) return r;
            }
        }
        if (!fallbackName.empty()) {
            if (const ExprList* r = forFamily(fallbackName)) return r;
        }
        return forSet("default");
    }

private:
    using Table = std::unordered_map<std::string, ExprList>;

    static std::string utf8(const std::filesystem::path& p) {
        const std::u8string s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    }

    static std::string familyOf(std::string s) {
        while (s.size() > 1 && s.back() >= '0' && s.back() <= '9') s.pop_back();
        return s;
    }

    static const ExprList* find(const Table& t, const std::string& name) {
        if (name.empty()) return nullptr;
        const auto it = t.find(strutil::toLower(name));
        return (it != t.end()) ? &it->second : nullptr;
    }

    static void add(Table& t, const std::string& key, const Expression* ex) {
        ExprList& l = t[key];
        if (std::find(l.begin(), l.end(), ex) == l.end()) l.push_back(ex);  // two aliases of one action count once
    }

    template <typename KeyFn>
    static void bind(const JsonValue& names, Table& t, const Expression* ex, KeyFn&& keyOf) {
        for (const JsonValue& n : names.asArray()) {
            const std::string s = strutil::toLower(n.asString());
            if (!s.empty()) add(t, strutil::toLower(keyOf(s)), ex);
        }
    }

    static void addValue(const JsonValue& j, Kind kind, int count, GenderExpression& g) {
        const float type = j["type"].asFloat(-1.0f);
        if (!(type >= 0.0f && type < static_cast<float>(count))) return;  // unknown index: ignored like OStim does
        auto num = [&](const char* key, float lo, float hi) { return std::clamp(j[key].asFloat(0.0f), lo, hi); };
        FaceValue v{};
        v.channel              = channelIndex(kind, static_cast<int>(type));
        v.baseValue            = num("baseValue", -200.0f, 200.0f);
        v.variance             = num("variance", 0.0f, 200.0f);
        v.speedMultiplier      = num("speedMultiplier", -200.0f, 200.0f);
        v.excitementMultiplier = num("excitementMultiplier", -10.0f, 10.0f);
        v.delay                = num("delay", 0.0f, 5.0f);
        v.delayVariance        = num("delayVariance", 0.0f, 5.0f);
        for (const FaceValue& o : g.values) {
            if (o.channel == v.channel) return;  // OStim keeps the first entry of a type
        }
        g.values.push_back(v);
        g.owns[kMap[v.channel].slot] = true;
    }

    static void parseGender(const JsonValue& j, GenderExpression& g) {
        g.duration = std::clamp(j["duration"].asFloat(0.5f), 0.05f, 30.0f);
        if (j["expression"].isObject()) addValue(j["expression"], Kind::Emotion, kNumEmotions, g);
        for (const JsonValue& m : j["modifiers"].asArray()) addValue(m, Kind::Modifier, kNumModifiers, g);
        for (const JsonValue& p : j["phonemes"].asArray()) addValue(p, Kind::Phoneme, kNumPhonemes, g);
        if (j["phonemes"].isArray()) g.owns[kMouth] = true;  // an empty list still claims the mouth and relaxes it
        for (const JsonValue& o : j["phonemeObjects"].asArray()) {
            if (strutil::toLower(o.asString()) == "tongue") g.tongue = true;
        }
    }

    static bool parseFile(const JsonValue& root, Expression& ex, std::string& err) {
        if (!root.isObject()) {
            err = "root is not an object";
            return false;
        }
        if (!root["female"].isObject() && !root["male"].isObject()) {
            err = "no \"female\" or \"male\" object";
            return false;
        }
        parseGender(root["female"], ex.female);
        parseGender(root["male"], ex.male);
        return true;
    }

    std::vector<std::unique_ptr<Expression>> expressions_;
    Table sets_, events_, actors_, targets_, families_;
    Stats stats_{};
};

// ============================================================================
//  Per-actor selection, layering and timing (script thread only)
// ============================================================================
struct Request {
    bool            isFemale     = true;
    bool            isClimaxing  = false;
    float           excitement   = 0.0f;     // 0..100
    float           speed01      = 0.0f;     // 0..1
    const ExprList* underlying   = nullptr;
    const ExprList* overrideExpr = nullptr;
};

class Director {
public:
    void setSeed(uint64_t seed) { rng_ = seed ? seed : 1; }

    const ExprLayer& update(Ped ped, const Request& rq, const Library& lib, uint64_t nowMs) {
        State& st = states_[Key{ped.a, ped.b}];
        const float dt = st.lastMs ? std::clamp(static_cast<float>(nowMs - st.lastMs) * 0.001f, 0.0f, 0.25f) : 0.0f;
        st.lastMs = nowMs;
        st.rq     = rq;

        // Climax outranks the oral/tongue override in this mod's layer order and lasts as long as the climax itself.
        const ExprList* overrideList = rq.isClimaxing ? nullptr : rq.overrideExpr;
        updateLoopLayer(st, st.override_, overrideList, dt);
        updateLoopLayer(st, st.underlying, rq.underlying, dt);
        if (st.event.expr && (st.event.timer -= dt) <= 0.0f) st.event.expr = nullptr;
        if (rq.isClimaxing && !(st.event.expr && st.eventIsClimax)) startEvent(st, lib.forEvent("climax"), true);

        for (int s = 0; s < kNumSlots; ++s) assignSlot(st, static_cast<Slot>(s));
        step(st, dt);
        return st.out;
    }

    void triggerEvent(Ped ped, const std::string& eventName, const Library& lib) {
        const auto it = states_.find(Key{ped.a, ped.b});
        if (it == states_.end()) return;  // no scene update yet: sex and excitement are unknown
        State& st = it->second;
        const bool climax = (eventName == "climax");
        if (st.rq.isClimaxing && st.event.expr && !climax) return;
        startEvent(st, lib.forEvent(eventName), climax);
    }

    void clearActor(Ped ped) { states_.erase(Key{ped.a, ped.b}); }
    void clearAll() { states_.clear(); }

    // Name of the file that currently drives the underlying layer ("" if none)
    std::string underlyingName(Ped ped) const {
        const auto it = states_.find(Key{ped.a, ped.b});
        return (it != states_.end() && it->second.underlying.expr) ? it->second.underlying.expr->name : std::string();
    }

private:
    // OStimNG MCM defaults SetExpressionDurationMin / Max
    static constexpr float kHoldMinSec = 1.0f;
    static constexpr float kHoldMaxSec = 3.0f;
    // OStimNG moves 1 / 3 / 5 points per 20 ms tick for underlying / event / override
    static constexpr float kRateUnderlying = 50.0f;
    static constexpr float kRateEvent      = 150.0f;
    static constexpr float kRateOverride   = 250.0f;
    static constexpr float kWeightPerSec   = 3.0f;

    struct Key {
        uint64_t a = 0;
        uint64_t b = 0;
        bool operator==(const Key& o) const { return a == o.a && b == o.b; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const { return static_cast<size_t>(k.a ^ (k.b * 0x9E3779B97F4A7C15ULL)); }
    };

    struct Layer {
        const ExprList*                list  = nullptr;
        const Expression*              expr  = nullptr;
        float                          timer = 0.0f;
        float                          rate  = kRateUnderlying;
        uint32_t                       pick  = 0;  // unique id of this pick, 0 = none
        std::array<float, kNumChannels> value{};
        std::array<float, kNumChannels> delay{};
    };

    struct State {
        Request  rq{};
        uint64_t lastMs        = 0;
        Layer    override_, event, underlying;
        bool     eventIsClimax = false;
        uint32_t slotPick[kNumSlots]   = {};
        float    slotWeight[kNumSlots] = {};
        bool     slotOwned[kNumSlots]  = {};
        bool     ballAboveGaze = false;
        float    tongue        = 0.0f;
        std::array<float, kNumChannels> cur{};
        std::array<float, kNumChannels> goal{};
        std::array<float, kNumChannels> delay{};
        std::array<float, kNumChannels> rate{};
        ExprLayer out{};
    };

    float rand01() {
        if (rng_ == 0) rng_ = rng::nextU64() | 1u;
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<float>(rng_ >> 40) / static_cast<float>(1u << 24);
    }

    void pick(const State& st, Layer& l, const ExprList& list, float rate) {
        const size_t n = list.size();
        l.expr = list[std::min(n - 1, static_cast<size_t>(rand01() * static_cast<float>(n)))];
        l.rate = rate;
        l.pick = ++nextPick_;
        l.value.fill(0.0f);
        l.delay.fill(0.0f);
        for (const FaceValue& v : l.expr->forSex(st.rq.isFemale).values) {
            const float x = v.baseValue + v.variance * rand01() + v.speedMultiplier * st.rq.speed01 +
                            v.excitementMultiplier * st.rq.excitement;
            l.value[v.channel] = std::isfinite(x) ? std::clamp(x, 0.0f, 100.0f) : 0.0f;
            l.delay[v.channel] = v.delay + v.delayVariance * rand01();
        }
    }

    void updateLoopLayer(const State& st, Layer& l, const ExprList* list, float dt) {
        l.timer -= dt;
        if (!list || list->empty()) {
            l.list = nullptr;
            l.expr = nullptr;
            return;
        }
        if (l.list == list && l.expr && l.timer > 0.0f) return;
        l.list  = list;
        l.timer = kHoldMinSec + (kHoldMaxSec - kHoldMinSec) * rand01();
        pick(st, l, *list, (&l == &st.override_) ? kRateOverride : kRateUnderlying);
    }

    void startEvent(State& st, const ExprList* list, bool climax) {
        if (!list || list->empty()) return;
        pick(st, st.event, *list, kRateEvent);
        st.event.timer   = st.event.expr->forSex(st.rq.isFemale).duration;
        st.eventIsClimax = climax;
    }

    static bool owns(const State& st, const Layer& l, Slot s) {
        return l.expr && l.expr->forSex(st.rq.isFemale).owns[s];
    }

    // Highest layer that defines the slot wins; new goals are set only when the owner or its pick changes.
    static void assignSlot(State& st, Slot s) {
        const Layer* l = owns(st, st.override_, s) ? &st.override_ : owns(st, st.event, s) ? &st.event
                       : owns(st, st.underlying, s) ? &st.underlying : nullptr;
        st.slotOwned[s] = (l != nullptr);
        if (s == kBall && l) st.ballAboveGaze = (l != &st.underlying);
        if (s == kMouth) st.tongue = (l && l->expr->forSex(st.rq.isFemale).tongue) ? 0.85f : 0.0f;
        const uint32_t pickId = l ? l->pick : 0;
        if (pickId == st.slotPick[s]) return;
        st.slotPick[s] = pickId;
        if (!l) return;  // the slot weight fades out; keep the last shape meanwhile
        for (int c = 0; c < kNumChannels; ++c) {
            if (kMap[c].slot != s) continue;
            st.goal[c]  = l->value[c];
            st.delay[c] = l->delay[c];
            st.rate[c]  = l->rate;
        }
    }

    static float approach(float cur, float goal, float maxStep) {
        return (cur < goal) ? std::min(cur + maxStep, goal) : std::max(cur - maxStep, goal);
    }

    static void step(State& st, float dt) {
        for (int c = 0; c < kNumChannels; ++c) {
            if (st.delay[c] > 0.0f) {
                st.delay[c] -= dt;
            } else {
                st.cur[c] = approach(st.cur[c], st.goal[c], st.rate[c] * dt);
            }
        }
        for (int s = 0; s < kNumSlots; ++s) {
            st.slotWeight[s] = approach(st.slotWeight[s], st.slotOwned[s] ? 1.0f : 0.0f, kWeightPerSec * dt);
        }
        mapChannels(st.cur, st.out);
        st.out.wEmotion      = st.slotWeight[kEmotion];
        st.out.wMouth        = st.slotWeight[kMouth];
        st.out.wLid          = st.slotWeight[kLid];
        st.out.wBrow         = st.slotWeight[kBrow];
        st.out.wBall         = st.slotWeight[kBall];
        st.out.ballBeatsGaze = st.ballAboveGaze ? 1.0f : 0.0f;
        st.out.tongueOut     = st.tongue;
    }

    std::unordered_map<Key, State, KeyHash> states_;
    uint64_t rng_      = 0;
    uint32_t nextPick_ = 0;
};

}  // namespace face_expr
}  // namespace ostim
