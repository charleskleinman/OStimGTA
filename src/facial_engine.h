// src/facial_engine.h — 4-layer OStim facial expression resolver (override > event > gaze > underlying),
// smooth per-ped interpolation, procedural blinking, breathing micro-motion, and GTA VI mood override.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>

#include "natives.h"

namespace ostim {

struct FacialPoseOut {
    float jawOpen       = 0.0f;
    float eyePitch      = 0.0f;
    float eyeYaw        = 0.0f;
    float blink         = 0.0f;
    float brow          = 0.0f;
    float tongueOut     = 0.0f;
    bool  moodDrivesJaw = false;
};

class FacialEngine {
public:
    // Verified GTA VI 1.0.2.1 concatenated facial mood JOAAT hashes
    static constexpr uint32_t kMoodNormal       = 0xD4C40235u;  // moodnormal
    static constexpr uint32_t kMoodHappy        = 0x2C823F84u;  // moodhappy
    static constexpr uint32_t kMoodTired        = 0x8F43E955u;  // moodtired
    static constexpr uint32_t kMoodStressed     = 0x8F4FA568u;  // moodstressed
    static constexpr uint32_t kMoodAgitated     = 0xC51610D7u;  // moodagitated
    static constexpr uint32_t kMoodScared       = 0xDD86AA56u;  // moodscared
    static constexpr uint32_t kMoodPanic        = 0xDE533BC6u;  // moodpanic (wide open mouth)
    static constexpr uint32_t kMoodElectrocuted = 0x6A5285B0u;  // moodelectrocuted (wide open mouth + intense climax)
    static constexpr uint32_t kMoodInjuredMed   = 0x6F4C55A2u;  // moodinjuredmedium (high-excitement penetrated/pain)
    static constexpr uint32_t kMoodSleeping     = 0x0B416790u;  // moodsleeping (closed eyes + soft lips)
    static constexpr uint32_t kMoodAngry        = 0x08322EB1u;  // moodangry
    static constexpr uint32_t kMoodAngryInjured = 0xAB85D7C4u;  // moodangryinjured

    struct Preset {
        float    jawOpen;
        float    eyePitch;
        float    eyeYaw;
        float    blink;
        float    brow;
        float    tongueOut;
        float    gazeWeight;   // 1.0 = full gaze override, 0.0 = expression locks eyes
        uint32_t moodHash;     // GTA VI facial mood hash (0 = neutral/clear)
    };

    void setIntensity(float intensity) {
        intensity_ = std::clamp(std::isfinite(intensity) ? intensity : 1.0f, 0.2f, 1.5f);
    }

    float getIntensity() const { return intensity_; }

    // Resolves the 4-layer facial expression stack for one actor and returns smoothly interpolated pose.
    // Layer precedence: overrideExpr > eventExpr (with eventDur) > gaze (lookPitch/lookYaw) > underlying (excitement/speed).
    FacialPoseOut updateActor(Ped ped,
                              float dt,
                              const std::string& overrideExpr,
                              const std::string& eventExpr,
                              float eventDur,
                              float excitement,
                              float normSpeed,
                              float lookPitch,
                              float lookYaw,
                              bool useNativeMood) {
        FacialPoseOut out{};
        if (!ped.valid()) return out;

        const float clampedDt = std::clamp(dt, 0.0005f, 0.12f);
        const float exc01     = std::clamp(excitement * 0.01f, 0.0f, 1.0f);
        const float spd01     = std::clamp(normSpeed, 0.0f, 1.0f);

        ActorFacialState& st = getOrCreateState(ped);

        // Refresh / start event expression timer if caller supplied a new event
        if (!eventExpr.empty() && eventDur > 0.0f) {
            if (eventExpr != st.lastEventToken || st.eventRemaining <= 0.05f) {
                st.activeEventExpr = eventExpr;
                st.eventRemaining  = eventDur;
                st.lastEventToken  = eventExpr;
            }
        } else if (eventExpr.empty()) {
            st.lastEventToken.clear();
        }

        if (st.eventRemaining > 0.0f) {
            st.eventRemaining = std::max(0.0f, st.eventRemaining - clampedDt);
            if (st.eventRemaining <= 0.0f) {
                st.activeEventExpr.clear();
            }
        }

        // ---- Internal rhythmic moan pulse ----
        // At high arousal, open the mouth in a breathing/thrust rhythm even when no moan SOUND event fired,
        // so the face "moans" rather than holding a static pose. Reuses the event path (relaxed base <-> open-mouth gasp).
        // Suppressed while an explicit override or a sound-driven event is active.
        const float arousalDrive = std::clamp(exc01 * 0.82f + spd01 * 0.18f, 0.0f, 1.0f);
        if (overrideExpr.empty() && st.activeEventExpr.empty()) {
            if (arousalDrive > 0.55f) {
                st.moanPulseTimer -= clampedDt;
                if (st.moanPulseTimer <= 0.0f) {
                    const float period = std::clamp(1.0f / (0.55f + 0.85f * arousalDrive + 0.55f * spd01), 0.55f, 1.6f);
                    st.activeEventExpr = "moan";
                    st.eventRemaining  = std::clamp(period * 0.52f, 0.34f, 0.72f);
                    st.lastEventToken  = "__auto_moan";
                    st.moanPulseTimer  = period;
                }
            } else if (arousalDrive < 0.45f) {
                st.moanPulseTimer = 0.5f;  // re-arm so the rhythm resumes promptly when arousal climbs again
            }
        }

        // ---- Layer 4: Underlying expression driven by excitement & speed ----
        Preset base = resolveUnderlyingPreset(exc01, spd01, excitement);

        // ---- Layer 3: Gaze target (applied before event/override unless eyes are closed) ----
        const float clampedLookPitch = std::clamp(lookPitch, -1.0f, 1.0f);
        const float clampedLookYaw   = std::clamp(lookYaw, -1.0f, 1.0f);

        // ---- Layer 2 & Layer 1: Event & Override precedence ----
        Preset chosen = base;
        float exprIntensity = 0.65f + 0.35f * exc01 + 0.15f * spd01;
        bool isOralBias = false;

        if (!overrideExpr.empty()) {
            chosen = resolveNamedPreset(overrideExpr, excitement, &isOralBias);
            exprIntensity = 0.85f + 0.25f * exc01;
        } else if (!st.activeEventExpr.empty() && st.eventRemaining > 0.0f) {
            const Preset ev = resolveNamedPreset(st.activeEventExpr, excitement, &isOralBias);
            // Smoothly fade event expression out over its last 0.25s
            const float evWeight = std::clamp(st.eventRemaining / 0.25f, 0.0f, 1.0f);
            chosen = blendPreset(base, ev, evWeight);
            exprIntensity = 0.80f + 0.30f * exc01 + 0.15f * spd01;
        }

        // Dynamic scaling by excitement, speed, and user facialIntensity multiplier
        const float fi  = intensity_;
        float tgtJaw    = std::clamp(chosen.jawOpen * exprIntensity * fi, 0.0f, 1.0f);
        float tgtBlink  = std::clamp(chosen.blink * (0.85f + 0.25f * exc01), 0.0f, 1.0f);
        float tgtBrow   = std::clamp(chosen.brow * (0.75f + 0.35f * exc01 + 0.15f * spd01) * fi, -1.0f, 1.0f);
        float tgtTongue = std::clamp(chosen.tongueOut, 0.0f, 1.0f);

        // Sustained half-lidded "heavy eyes" that deepen with arousal (relaxed pleasure — a held partial close, not a blink).
        float arousalLid = std::clamp((0.12f + 0.42f * exc01 + 0.10f * spd01) * fi, 0.0f, 0.65f);
        if (isOralBias) arousalLid *= 0.35f;  // oral look keeps the eyes more open / gazing up
        tgtBlink = std::max(tgtBlink, arousalLid);

        // Blend Layer 3 gaze with expression eye bias
        const float gw = std::clamp(chosen.gazeWeight * (1.0f - tgtBlink * 0.65f), 0.0f, 1.0f);
        float tgtEyePitch = std::clamp(chosen.eyePitch * (1.0f - gw) + clampedLookPitch * gw, -1.0f, 1.0f);
        float tgtEyeYaw   = std::clamp(chosen.eyeYaw * (1.0f - gw) + clampedLookYaw * gw, -1.0f, 1.0f);
        if (isOralBias && std::fabs(clampedLookPitch) < 0.02f) {
            tgtEyePitch = std::clamp(tgtEyePitch + 0.18f, -1.0f, 1.0f);
        }

        // ---- Procedural breathing micro-motion (frequency scales with excitement & speed) ----
        const float breathHz = 0.28f + 0.32f * exc01 + 0.22f * spd01;
        st.breathPhase += clampedDt * breathHz * 6.2831853f;
        if (st.breathPhase > 628.31853f) st.breathPhase -= 628.31853f;
        const float breathWave = std::sin(st.breathPhase);
        const float breathAmp  = 0.025f + 0.065f * exc01 + 0.035f * spd01;

        if (chosen.jawOpen > 0.001f) {
            tgtJaw = std::clamp(tgtJaw + breathWave * breathAmp, 0.0f, 1.0f);
        }
        tgtBrow = std::clamp(tgtBrow + breathWave * (breathAmp * 0.55f), -1.0f, 1.0f);

        // ---- Procedural natural blinking every 2.5 - 5.5 seconds ----
        const float procBlink = stepBlink(st, clampedDt);
        tgtBlink = std::max(tgtBlink, procBlink);

        // ---- Smooth exponential interpolation per ped ----
        const float jawAlpha    = 1.0f - std::exp(-clampedDt * 9.5f);
        const float eyeAlpha    = 1.0f - std::exp(-clampedDt * 12.0f);
        const float blinkAlpha  = 1.0f - std::exp(-clampedDt * 24.0f);
        const float browAlpha   = 1.0f - std::exp(-clampedDt * 7.5f);
        const float tongueAlpha = 1.0f - std::exp(-clampedDt * 12.0f);

        st.current.jawOpen   += (tgtJaw      - st.current.jawOpen)   * jawAlpha;
        st.current.eyePitch  += (tgtEyePitch - st.current.eyePitch)  * eyeAlpha;
        st.current.eyeYaw    += (tgtEyeYaw   - st.current.eyeYaw)    * eyeAlpha;
        st.current.blink     += (tgtBlink    - st.current.blink)     * blinkAlpha;
        st.current.brow      += (tgtBrow     - st.current.brow)      * browAlpha;
        st.current.tongueOut += (tgtTongue   - st.current.tongueOut) * tongueAlpha;

        // ---- GTA VI native facial mood override (priority 5 = internal 47, refreshed every ~1.5s) ----
        if (useNativeMood) {
            st.moodRefreshTimer += clampedDt;
            const bool moodChanged = (chosen.moodHash != st.appliedMoodHash);
            const bool needRefresh = (chosen.moodHash != 0 && st.moodRefreshTimer >= 1.5f);
            if (moodChanged || needRefresh) {
                if (chosen.moodHash != 0) {
                    nat::setPlayerFacialMood(ped, chosen.moodHash, 5);
                } else if (st.appliedMoodHash != 0) {
                    nat::clearPlayerFacialMood(ped);
                }
                st.appliedMoodHash  = chosen.moodHash;
                st.usedNativeMood   = (chosen.moodHash != 0);
                st.moodRefreshTimer = 0.0f;
            }
            st.current.moodDrivesJaw = st.usedNativeMood;
        } else {
            if (st.usedNativeMood) {
                nat::clearPlayerFacialMood(ped);
                nat::clearFacialIdleAnimOverride(ped);
                st.appliedMoodHash  = 0;
                st.usedNativeMood   = false;
                st.moodRefreshTimer = 0.0f;
            }
            st.current.moodDrivesJaw = false;
        }

        return st.current;
    }

    // Convenience helper to push a timed event expression explicitly without calling updateActor yet.
    void triggerEvent(Ped ped, const std::string& eventExpr, float durationSec) {
        if (!ped.valid() || eventExpr.empty() || durationSec <= 0.0f) return;
        ActorFacialState& st = getOrCreateState(ped);
        st.activeEventExpr = eventExpr;
        st.eventRemaining  = durationSec;
        st.lastEventToken  = eventExpr;
    }

    void clearActor(Ped ped) {
        const PedKey key{ped.a, ped.b};
        auto it = states_.find(key);
        if (it != states_.end()) {
            if (it->second.usedNativeMood && nat::doesEntityExist(ped)) {
                nat::clearPlayerFacialMood(ped);
                nat::clearFacialIdleAnimOverride(ped);
            }
            states_.erase(it);
        }
    }

    void clearAll() {
        for (const auto& kv : states_) {
            if (kv.second.usedNativeMood) {
                const Ped p{kv.first.a, kv.first.b};
                if (nat::doesEntityExist(p)) {
                    nat::clearPlayerFacialMood(p);
                    nat::clearFacialIdleAnimOverride(p);
                }
            }
        }
        states_.clear();
    }

private:
    struct PedKey {
        uint64_t a = 0;
        uint64_t b = 0;
        bool operator==(const PedKey& o) const { return a == o.a && b == o.b; }
    };

    struct PedKeyHash {
        size_t operator()(const PedKey& k) const {
            return static_cast<size_t>(k.a ^ (k.b * 0x9E3779B97F4A7C15ULL));
        }
    };

    struct ActorFacialState {
        FacialPoseOut current{};
        std::string   activeEventExpr;
        std::string   lastEventToken;
        float         eventRemaining  = 0.0f;
        float         breathPhase     = 0.0f;
        float         blinkCooldown   = 3.2f;
        float         blinkElapsed    = -1.0f;  // >= 0 while blinking
        uint32_t      rngState         = 0x12345678u;
        uint32_t      appliedMoodHash  = 0;
        float         moodRefreshTimer = 0.0f;
        float         moanPulseTimer   = 0.9f;  // internal rhythmic open-mouth cadence at high arousal
        bool          usedNativeMood   = false;
    };

    static float nextRand01(uint32_t& state) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }

    ActorFacialState& getOrCreateState(Ped ped) {
        const PedKey key{ped.a, ped.b};
        auto it = states_.find(key);
        if (it != states_.end()) return it->second;

        ActorFacialState st{};
        const uint64_t mix = ped.a ^ (ped.b * 0x9E3779B97F4A7C15ULL) ^ 0xA5A55A5Au;
        st.rngState      = static_cast<uint32_t>(mix ^ (mix >> 32)) | 1u;
        st.breathPhase   = nextRand01(st.rngState) * 6.2831853f;
        st.blinkCooldown = 2.5f + nextRand01(st.rngState) * 3.0f;
        auto res = states_.emplace(key, std::move(st));
        return res.first->second;
    }

    static float stepBlink(ActorFacialState& st, float dt) {
        constexpr float kCloseDur = 0.065f;
        constexpr float kHoldDur  = 0.030f;
        constexpr float kOpenDur  = 0.115f;
        constexpr float kTotalDur = kCloseDur + kHoldDur + kOpenDur;

        if (st.blinkElapsed >= 0.0f) {
            st.blinkElapsed += dt;
            if (st.blinkElapsed >= kTotalDur) {
                st.blinkElapsed  = -1.0f;
                st.blinkCooldown = 2.5f + nextRand01(st.rngState) * 3.0f;
                return 0.0f;
            }
            if (st.blinkElapsed < kCloseDur) {
                return st.blinkElapsed / kCloseDur;
            }
            if (st.blinkElapsed < kCloseDur + kHoldDur) {
                return 1.0f;
            }
            return 1.0f - (st.blinkElapsed - (kCloseDur + kHoldDur)) / kOpenDur;
        }

        st.blinkCooldown -= dt;
        if (st.blinkCooldown <= 0.0f) {
            st.blinkElapsed = 0.0f;
        }
        return 0.0f;
    }

    static Preset blendPreset(const Preset& a, const Preset& b, float t) {
        const float u = 1.0f - t;
        Preset p{};
        p.jawOpen    = a.jawOpen    * u + b.jawOpen    * t;
        p.eyePitch   = a.eyePitch   * u + b.eyePitch   * t;
        p.eyeYaw     = a.eyeYaw     * u + b.eyeYaw     * t;
        p.blink      = a.blink      * u + b.blink      * t;
        p.brow       = a.brow       * u + b.brow       * t;
        p.tongueOut  = a.tongueOut  * u + b.tongueOut  * t;
        p.gazeWeight = a.gazeWeight * u + b.gazeWeight * t;
        p.moodHash   = (t >= 0.5f) ? b.moodHash : a.moodHash;
        return p;
    }

    static std::string normalizeExprName(const std::string& raw) {
        std::string s;
        s.reserve(raw.size());
        for (char ch : raw) {
            const unsigned char c = static_cast<unsigned char>(ch);
            if (std::isalpha(c)) {
                s.push_back(static_cast<char>(std::tolower(c)));
            }
        }
        return s;
    }

    static Preset resolveNamedPreset(const std::string& rawName, float excitement = 0.0f, bool* outOralBias = nullptr) {
        if (outOralBias) *outOralBias = false;
        const std::string n = normalizeExprName(rawName);

        // Calibrated OStimNG expression archetypes -> verified GTA VI 1.0.2.1 facial moods
        // { jawOpen, eyePitch, eyeYaw, blink, brow, tongueOut, gazeWeight, moodHash }
        if (n == "tongue" || n == "licking") {
            return {0.85f, 0.06f, 0.0f, 0.08f, 0.22f, 0.85f, 0.85f, kMoodPanic};
        }
        if (n == "openmouth" || n == "blowjob" || n == "oral" || n == "deepthroating") {
            if (outOralBias) *outOralBias = true;
            return {0.85f, 0.08f, 0.0f, 0.08f, 0.25f, 0.15f, 0.85f, kMoodPanic};
        }
        if (n == "climax" || n == "orgasm") {
            // Ecstatic open-mouth gasp — soft (not furrowed) brow, eyes rolled/half-shut; NOT the electrocuted agony face.
            return {0.92f, 0.28f, 0.0f, 0.52f, 0.22f, 0.0f, 0.25f, kMoodPanic};
        }
        if (n == "moan" || n == "gasp") {
            // Open-mouth moan pulse — soft raised brow (pleasure), never the scared/stressed pain face.
            return {0.62f, 0.16f, 0.0f, 0.28f, 0.24f, 0.0f, 0.55f, kMoodPanic};
        }
        if (n == "penetrated") {
            // Gasp of being filled — open mouth at higher arousal, relaxed brow; soft "tired" pleasure when calm.
            const uint32_t m = (excitement >= 55.0f) ? kMoodPanic : kMoodTired;
            const float    jaw = (excitement >= 55.0f) ? 0.58f : 0.34f;
            return {jaw, 0.12f, 0.0f, 0.22f, 0.20f, 0.0f, 0.55f, m};
        }
        if (n == "stimulated" || n == "pleasure" || n == "excited") {
            // Relaxed heavy-lidded pleasure — always "tired" (never stressed), soft raised brow, lips softly parted.
            return {0.30f, 0.12f, 0.0f, 0.34f, 0.20f, 0.0f, 0.60f, kMoodTired};
        }
        if (n == "kissing" || n == "kiss") {
            return {0.0f, 0.0f, 0.0f, 0.95f, 0.12f, 0.0f, 0.10f, kMoodSleeping};
        }
        if (n == "sleeping" || n == "sleep") {
            return {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, kMoodSleeping};
        }
        if (n == "happy" || n == "teasing" || n == "smile" || n == "tickled") {
            return {0.18f, 0.04f, 0.0f, 0.05f, 0.25f, 0.0f, 0.90f, kMoodHappy};
        }
        if (n == "shy" || n == "embarrassed" || n == "blush") {
            return {0.06f, -0.22f, 0.14f, 0.18f, 0.18f, 0.0f, 0.65f, kMoodTired};
        }
        if (n == "spank" || n == "rough") {
            return {0.58f, 0.14f, 0.0f, 0.22f, 0.75f, 0.0f, 0.50f, kMoodAngryInjured};
        }
        if (n == "intense") {
            // Intense pleasure, not anguish — wide open mouth with a soft brow (no agitated/injured face).
            return {0.66f, 0.18f, 0.0f, 0.30f, 0.26f, 0.0f, 0.50f, kMoodPanic};
        }
        // "neutral" / "default" / unknown
        return {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, kMoodNormal};
    }

    static Preset resolveUnderlyingPreset(float exc01, float spd01, float excitement) {
        // Relaxed pleasure arousal ramp: neutral -> happy -> heavy-lidded "tired" pleasure, deepening but NEVER painful.
        // The mouth is held soft/parted here; the open-mouth gasps come from the rhythmic moan pulse & sound events,
        // so the sustained build reads as a relaxed, lost-in-it face rather than a stressed/injured one.
        const float drive = std::clamp(exc01 * 0.82f + spd01 * 0.18f, 0.0f, 1.0f);
        const Preset pNeutral  = resolveNamedPreset("neutral", excitement);
        const Preset pHappy    = resolveNamedPreset("happy", excitement);
        const Preset pPleasure = resolveNamedPreset("pleasure", excitement);  // tired, relaxed

        // Deep pleasure: still the relaxed "tired" mood, but lips softly parted, lids heavy, brow soft-raised.
        Preset pDeep     = pPleasure;
        pDeep.jawOpen    = 0.34f;   // softly parted lips (additive jaw + breathing pulse); gasps open further
        pDeep.blink      = 0.46f;   // heavy, half-closed lids
        pDeep.brow       = 0.24f;   // soft raised brow (pleasure), never furrowed
        pDeep.eyePitch   = 0.14f;
        pDeep.gazeWeight = 0.45f;
        pDeep.moodHash   = kMoodTired;

        if (drive < 0.18f) {
            return blendPreset(pNeutral, pHappy, drive / 0.18f);
        }
        if (drive < 0.50f) {
            return blendPreset(pHappy, pPleasure, (drive - 0.18f) / 0.32f);
        }
        return blendPreset(pPleasure, pDeep, (drive - 0.50f) / 0.50f);
    }

    std::unordered_map<PedKey, ActorFacialState, PedKeyHash> states_;
    float                                                  intensity_ = 1.0f;
};

}  // namespace ostim
