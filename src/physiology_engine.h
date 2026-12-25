// src/physiology_engine.h — Block 1 Physiology, Skin & Visual Feedback Engine for OStimGTA.
//
// Implements three tightly coupled Skyrim OStim addon equivalents natively for GTA VI:
//   1. OCum Ascended (CumSystem):
//        - Level 1: Directed PTFX bursts from MH_C_PenisTip synced to PPA climax arterial throbs
//        - Level 2: Context-aware body stain layers (Face/Chest/Belly/Back/Thighs/Pelvis) + ground decals
//        - Level 3: Drying/persistence timers, automatic water wash (IS_ENTITY_IN_WATER), manual clean
//   2. OSweat (Wet Function) & OBlush (SweatBlushSystem):
//        - Smooth excitement/stamina/speed/climax-driven skin sweat + wetness specular sheen
//        - Excitement & climax-driven facial blush with warm Afterglow linger & post-scene decay
//   3. OInflation / Belly Morph (InflationSystem):
//        - Smooth automatic belly inflation on internal climax using GTA VI's verified 37-channel
//          CrExpressions morphs (belly_round ch 10 + belly_fat ch 8), stacking on multi-climax
//          and gradually deflating back to exact actor baseline without overwriting saved shapes.
//
// Architecture:
//   - namespace ostim::phys    : 100% pure, deterministic math & state machines (zero Windows/RAGE deps,
//                                standalone unit-testable via g++ -DOSTIM_PHYS_PURE_ONLY).
//   - namespace ostim::phys_rt : scriptMain-fiber GTA VI driver wiring natives.h, ppa_engine.h & undress_metaped.h.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace ostim::phys {

constexpr float kPi       = 3.14159265358979323846f;
constexpr float kTau      = 6.28318530717958647692f;
constexpr float kRadToDeg = 180.0f / kPi;

inline float smoothstep01(float x) {
    const float u = std::clamp(x, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

// ============================================================================
//  1. OCum Ascended — Context, Spurts, Body Layers & Drying/Wash
// ============================================================================
enum class CumContext : uint8_t {
    Ground          = 0,
    InternalVaginal = 1,
    InternalAnal    = 2,
    Oral            = 3,
    Facial          = 4,
    ChestBelly      = 5,
    BackGlutes      = 6,
    Thighs          = 7,
};

enum class CumZone : uint8_t {
    Face   = 0,
    Chest  = 1,
    Belly  = 2,
    Back   = 3,
    Thighs = 4,
    Pelvis = 5,
    COUNT  = 6,
};

struct CumContextInput {
    uint8_t penisTargetMode    = 0;      // 0=None, 1=Oral, 2=Handjob, 3=Other, 4=Vaginal, 5=Anal
    bool    isPullout          = false;  // scene tagged pullout / cumon* / facial / external
    bool    isFacialTagged     = false;  // explicit facial / bukkake tag
    bool    isChestTagged      = false;  // boobjob / titjob / chest / belly tag
    bool    isBackTagged       = false;  // doggy / behind / back / ass pullout tag
    bool    isThighTagged      = false;  // thighjob / legs tag
    bool    partnerGivingOral  = false;
    bool    hasPartner         = false;
    float   distToPartnerFace  = 9.9f;   // meters
    float   distToPartnerTorso = 9.9f;   // meters
    float   distToPartnerPelvis = 9.9f;  // meters
    float   depth01            = 0.0f;   // PPA live penetration depth 0..1
};

inline CumContext classifyCumContext(const CumContextInput& in) {
    if (!in.hasPartner) return CumContext::Ground;

    // Explicit external / pullout tags take top priority
    if (in.isFacialTagged) return CumContext::Facial;
    if (in.isChestTagged)  return CumContext::ChestBelly;
    if (in.isBackTagged && in.isPullout) return CumContext::BackGlutes;
    if (in.isThighTagged)  return CumContext::Thighs;

    if (in.isPullout) {
        if (in.distToPartnerFace <= 0.58f)  return CumContext::Facial;
        if (in.distToPartnerTorso <= 0.68f) return CumContext::ChestBelly;
        if (in.distToPartnerPelvis <= 0.65f) return CumContext::Thighs;
        return CumContext::Ground;
    }

    // Internal penetration modes (unless pulled far out)
    if (in.penisTargetMode == 4 && in.distToPartnerPelvis <= 0.55f) {
        return CumContext::InternalVaginal;
    }
    if (in.penisTargetMode == 5 && in.distToPartnerPelvis <= 0.55f) {
        return CumContext::InternalAnal;
    }

    // Oral
    if (in.penisTargetMode == 1 || in.partnerGivingOral) {
        return (in.distToPartnerFace <= 0.24f) ? CumContext::Oral : CumContext::Facial;
    }

    // Handjob / Boobjob / Other close-range external
    if (in.penisTargetMode == 2 || in.penisTargetMode == 3) {
        if (in.distToPartnerFace <= 0.42f)   return CumContext::Facial;
        if (in.distToPartnerTorso <= 0.65f)  return CumContext::ChestBelly;
        if (in.distToPartnerPelvis <= 0.65f) return CumContext::Thighs;
    }

    // Pure geometry fallback
    if (in.distToPartnerFace <= 0.48f)   return CumContext::Facial;
    if (in.distToPartnerTorso <= 0.65f)  return CumContext::ChestBelly;
    if (in.distToPartnerPelvis <= 0.65f) return CumContext::Thighs;
    return CumContext::Ground;
}

inline bool isInternalCumContext(CumContext ctx) {
    return ctx == CumContext::InternalVaginal || ctx == CumContext::InternalAnal;
}

inline CumZone primaryZoneForContext(CumContext ctx) {
    switch (ctx) {
        case CumContext::Facial:          return CumZone::Face;
        case CumContext::Oral:            return CumZone::Face;
        case CumContext::ChestBelly:      return CumZone::Chest;
        case CumContext::BackGlutes:      return CumZone::Back;
        case CumContext::Thighs:          return CumZone::Thighs;
        case CumContext::InternalVaginal:
        case CumContext::InternalAnal:    return CumZone::Pelvis;
        default:                          return CumZone::Pelvis;
    }
}

struct CumZoneLayer {
    float intensity   = 0.0f;  // 0..1 visual opacity / intensity
    int   layers      = 0;     // 0..3 accumulated climaxes
    float ageSec      = 0.0f;  // seconds since last deposit
    float maxLifeSec  = 180.0f;
};

struct PedCumState {
    CumZoneLayer zones[static_cast<size_t>(CumZone::COUNT)]{};
    bool         dirtyDecalApply[static_cast<size_t>(CumZone::COUNT)]{};

    float maxIntensity() const {
        float m = 0.0f;
        for (const auto& z : zones) m = std::max(m, z.intensity);
        return m;
    }

    int totalLayers() const {
        int sum = 0;
        for (const auto& z : zones) sum += z.layers;
        return sum;
    }

    bool hasAny() const { return maxIntensity() > 0.01f; }

    void addDeposit(CumZone zone, float amount, float durationSec) {
        const size_t idx = static_cast<size_t>(zone);
        if (idx >= static_cast<size_t>(CumZone::COUNT)) return;
        CumZoneLayer& z = zones[idx];
        z.layers     = std::min(3, z.layers + 1);
        z.intensity  = std::clamp(z.intensity + std::clamp(amount, 0.10f, 1.0f), 0.0f, 1.0f);
        z.ageSec     = 0.0f;
        z.maxLifeSec = std::clamp(durationSec, 15.0f, 1200.0f);
        dirtyDecalApply[idx] = true;
    }

    // Smooth drying & fade out. Returns true if all layers dried away cleanly on this tick.
    bool tickDecay(float dtSec) {
        if (dtSec <= 0.0f) return false;
        bool hadAny = hasAny();
        for (auto& z : zones) {
            if (z.intensity <= 0.0f) continue;
            z.ageSec += dtSec;
            const float life = std::max(15.0f, z.maxLifeSec);
            // Stay vivid for first 55% of duration, then fade smoothly to 0 over the remaining 45%
            const float fadeStart = life * 0.55f;
            if (z.ageSec >= life) {
                z.intensity = 0.0f;
                z.layers    = 0;
                z.ageSec    = 0.0f;
            } else if (z.ageSec > fadeStart) {
                const float rem01 = 1.0f - (z.ageSec - fadeStart) / (life - fadeStart);
                z.intensity = std::min(z.intensity, std::clamp(rem01, 0.0f, 1.0f));
            }
        }
        return hadAny && !hasAny();
    }

    void clearAll() {
        for (size_t i = 0; i < static_cast<size_t>(CumZone::COUNT); ++i) {
            zones[i]           = CumZoneLayer{};
            dirtyDecalApply[i] = false;
        }
    }
};

// Synchronized climax spurt pulse generator:
// Fires 4..7 decaying spurts aligned to PPA climaxThrob peaks (or 1.95 Hz fallback pulse train).
struct ClimaxSpurtTracker {
    bool       active          = false;
    CumContext context         = CumContext::Ground;
    int        receiverSlot    = -1;
    float      elapsedSec      = 0.0f;
    float      durationSec     = 5.0f;
    int        spurtsFired     = 0;
    int        maxSpurts       = 6;
    float      cooldownSec     = 0.0f;
    float      prevThrob       = 0.0f;
    bool       decalCommitted  = false;
    bool       inflatCommitted = false;

    void start(CumContext ctx, int targetSlot, float durSec, float strength) {
        active          = true;
        context         = ctx;
        receiverSlot    = targetSlot;
        elapsedSec      = 0.0f;
        durationSec     = std::clamp(durSec, 1.0f, 20.0f);
        spurtsFired     = 0;
        maxSpurts       = std::clamp(static_cast<int>(std::lround(4.0f + 2.0f * std::clamp(strength, 0.2f, 2.0f))), 3, 8);
        cooldownSec     = 0.0f;
        prevThrob       = 0.0f;
        decalCommitted  = false;
        inflatCommitted = false;
    }

    void stop() { active = false; }

    struct SpurtOutput {
        bool  firePtfx        = false;
        float burstScale      = 0.0f;  // 0.15 .. 1.4
        bool  applyBodyDecal  = false;
        bool  applyWorldDecal = false;
        bool  triggerInflation = false;
    };

    // Steps the climax spurt tracker; uses live PPA climaxThrob if available, otherwise deterministic 1.95 Hz wave.
    SpurtOutput step(float dtSec, float ppaThrob, bool hasLivePpaThrob, float depth01, float strength) {
        SpurtOutput out{};
        if (!active || dtSec <= 0.0f) return out;

        elapsedSec += dtSec;
        if (cooldownSec > 0.0f) cooldownSec = std::max(0.0f, cooldownSec - dtSec);

        if (elapsedSec >= durationSec || spurtsFired >= maxSpurts) {
            if (elapsedSec >= durationSec) active = false;
            return out;
        }

        const float clampedStr = std::clamp(strength, 0.0f, 2.0f);
        if (clampedStr <= 0.01f) return out;

        // Compute pulse envelope (matching ppa_engine.h 1.95 Hz decaying pulse train)
        float wave = ppaThrob;
        if (!hasLivePpaThrob) {
            const float decay   = std::exp(-elapsedSec * 0.24f);
            const float rawWave = 0.5f + 0.5f * std::sin(elapsedSec * kTau * 1.95f - kPi * 0.5f);
            wave = std::pow(std::clamp(rawWave, 0.0f, 1.0f), 1.6f) * decay;
        }

        // Trigger on rising edge crossing 0.34 (or immediately on first pulse at t >= 0.08s)
        const bool risingEdge = (wave >= 0.34f && prevThrob < 0.34f) ||
                                (spurtsFired == 0 && elapsedSec >= 0.08f);
        prevThrob = wave;

        if (risingEdge && cooldownSec <= 0.0f && spurtsFired < maxSpurts) {
            ++spurtsFired;
            cooldownSec = 0.34f;  // minimum gap between discrete spurts

            const float decayIdx = std::pow(0.84f, static_cast<float>(spurtsFired - 1));
            const bool deeplyInternal = isInternalCumContext(context) && (depth01 > 0.45f);

            // Level 1: PTFX burst (suppressed while deeply internal; subtle overflow on final pulse)
            if (!deeplyInternal) {
                out.firePtfx   = true;
                out.burstScale = std::clamp(0.42f * clampedStr * decayIdx, 0.14f, 1.35f);
            } else if (spurtsFired >= maxSpurts - 1) {
                // Subtle creampie overflow drip near end of climax
                out.firePtfx   = true;
                out.burstScale = std::clamp(0.18f * clampedStr, 0.10f, 0.35f);
            }

            // Level 2: Commit body stain on 2nd spurt (or 1st if maxSpurts <= 2)
            if (!decalCommitted && (spurtsFired >= 2 || spurtsFired == maxSpurts)) {
                decalCommitted = true;
                if (context == CumContext::Ground) {
                    out.applyWorldDecal = true;
                } else {
                    out.applyBodyDecal = true;
                }
            }

            // Trigger OInflation on first spurt of an internal climax
            if (!inflatCommitted && isInternalCumContext(context)) {
                inflatCommitted      = true;
                out.triggerInflation = true;
            }
        }
        return out;
    }
};

// Converts a normalized 3D world direction vector into RAGE Euler rotation (pitchDeg, rollDeg, yawDeg)
// suitable for START_PARTICLE_FX_NON_LOOPED_AT_COORD.
inline void dirToEulerDeg(const float dir[3], float outRotDeg[3]) {
    float dx = dir[0], dy = dir[1], dz = dir[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len < 1e-5f) {
        outRotDeg[0] = 0.0f;
        outRotDeg[1] = 0.0f;
        outRotDeg[2] = 0.0f;
        return;
    }
    dx /= len;
    dy /= len;
    dz /= len;
    const float horiz = std::sqrt(dx * dx + dy * dy);
    outRotDeg[0] = std::atan2(dz, horiz) * kRadToDeg;        // pitch (+up)
    outRotDeg[1] = 0.0f;                                      // roll
    outRotDeg[2] = std::atan2(-dx, dy) * kRadToDeg;           // GTA heading yaw (+Y forward)
}

// ============================================================================
//  2. OSweat (Wet Function) & OBlush — Continuous Skin Physiology
// ============================================================================
struct SweatBlushState {
    float sweat01            = 0.0f;   // 0..1 skin sweat & specular wetness
    float blush01            = 0.0f;   // 0..1 cheek/neck rosy blush
    float sceneActiveSec     = 0.0f;   // cumulative active scene exertion time
    bool  appliedWetness     = false;  // tracks whether wetness was pushed so we clear cleanly once
    bool  appliedBlush       = false;  // tracks whether blush overlay was pushed
    float lastAppliedSweat   = -1.0f;
    float lastAppliedBlush   = -1.0f;

    void reset() {
        sweat01          = 0.0f;
        blush01          = 0.0f;
        sceneActiveSec   = 0.0f;
        appliedWetness   = false;
        appliedBlush     = false;
        lastAppliedSweat = -1.0f;
        lastAppliedBlush = -1.0f;
    }

    bool isActive() const {
        return sweat01 > 0.01f || blush01 > 0.01f || appliedWetness || appliedBlush;
    }
};

struct SweatBlushInput {
    bool  inScene        = false;
    bool  isClimaxing    = false;
    bool  isAfterglow    = false;
    bool  isIdlePose     = false;
    float excitement01   = 0.0f;   // 0..1
    float stamina01      = 1.0f;   // 1 = fresh, 0.15 = fatigued
    float displaySpeed   = 1.0f;   // animation speed
    bool  sweatEnabled   = true;
    float sweatStrength  = 1.0f;   // 0..2
    bool  blushEnabled   = true;
    float blushStrength  = 1.0f;   // 0..2
};

inline void stepSweatBlush(SweatBlushState& st, const SweatBlushInput& in, float dtSec) {
    if (dtSec <= 0.0f) return;
    const float dt = std::min(dtSec, 0.25f);

    // ---- Sweat dynamics ----
    if (in.sweatEnabled && in.sweatStrength > 0.01f) {
        const float str = std::clamp(in.sweatStrength, 0.0f, 2.0f);
        if (in.inScene) {
            if (!in.isIdlePose) {
                st.sceneActiveSec = std::min(600.0f, st.sceneActiveSec + dt);
            }
            const float fatigue01 = std::clamp((1.0f - in.stamina01) / 0.85f, 0.0f, 1.0f);
            const float dur01     = smoothstep01(st.sceneActiveSec / 95.0f);
            const float speed01   = std::clamp((in.displaySpeed - 0.6f) / 2.2f, 0.0f, 1.0f);

            float targetSweat = (0.42f * in.excitement01 +
                                 0.34f * fatigue01 +
                                 0.22f * dur01 +
                                 0.14f * speed01) * str;
            if (in.isClimaxing) {
                targetSweat = std::max(targetSweat, (0.82f + 0.18f * fatigue01) * str);
            }
            targetSweat = std::clamp(targetSweat, 0.0f, 1.0f);

            // Rise smoothly with exertion; cool down slowly during afterglow/idle
            const float tau = (targetSweat >= st.sweat01)
                                  ? (in.isClimaxing ? 1.8f : 14.0f)
                                  : (in.isAfterglow ? 42.0f : 55.0f);
            const float alpha = 1.0f - std::exp(-dt / tau);
            st.sweat01 += (targetSweat - st.sweat01) * alpha;
        } else {
            // Post-scene natural sweat evaporation (~80s cooldown)
            const float alpha = 1.0f - std::exp(-dt / 80.0f);
            st.sweat01 += (0.0f - st.sweat01) * alpha;
            if (st.sweat01 < 0.008f) st.sweat01 = 0.0f;
            st.sceneActiveSec = std::max(0.0f, st.sceneActiveSec - dt * 1.5f);
        }
    } else {
        st.sweat01 = 0.0f;
    }

    // ---- Blush dynamics ----
    if (in.blushEnabled && in.blushStrength > 0.01f) {
        const float str = std::clamp(in.blushStrength, 0.0f, 2.0f);
        if (in.inScene) {
            float targetBlush = smoothstep01((in.excitement01 - 0.15f) / 0.78f) * 0.78f * str;
            if (in.isClimaxing) {
                targetBlush = std::max(targetBlush, 1.0f * str);
            } else if (in.isAfterglow) {
                targetBlush = std::max(targetBlush, 0.65f * str);
            }
            targetBlush = std::clamp(targetBlush, 0.0f, 1.0f);

            const float tau = (targetBlush >= st.blush01)
                                  ? (in.isClimaxing ? 0.9f : 4.5f)
                                  : (in.isAfterglow ? 18.0f : 14.0f);
            const float alpha = 1.0f - std::exp(-dt / tau);
            st.blush01 += (targetBlush - st.blush01) * alpha;
        } else {
            // Post-scene blush fades over ~30s
            const float alpha = 1.0f - std::exp(-dt / 30.0f);
            st.blush01 += (0.0f - st.blush01) * alpha;
            if (st.blush01 < 0.008f) st.blush01 = 0.0f;
        }
    } else {
        st.blush01 = 0.0f;
    }
}

// Maps sweat01 (0..1) into RAGE SET_PED_WETNESS_HEIGHT (-0.80 dry -> +1.05 glossy full body).
inline float computeWetnessHeight(float sweat01) {
    const float u = std::clamp(sweat01, 0.0f, 1.0f);
    if (u <= 0.12f) return -1.0f;
    const float s = smoothstep01((u - 0.12f) / 0.88f);
    return -0.55f + 1.60f * s;  // rises smoothly from torso/waist sheen to full-body sweat gloss
}

// ============================================================================
//  3. OInflation / Belly Morph (Cumflation) — Smooth CrExpressions Belly State
// ============================================================================
struct InflationState {
    float currentAmount   = 0.0f;    // current smoothed inflation level (0 .. 1.65)
    float targetAmount    = 0.0f;    // target peak inflation level
    float holdTimerSec    = 0.0f;    // brief peak hold before gradual deflation begins
    float durationSec     = 120.0f;  // deflation duration (seconds)
    int   stackCount      = 0;       // number of internal climaxes accumulated
    bool  appliedToMorph  = false;   // true while non-zero offset is active on ped CrExpressions

    void reset() {
        currentAmount  = 0.0f;
        targetAmount   = 0.0f;
        holdTimerSec   = 0.0f;
        stackCount     = 0;
        appliedToMorph = false;
    }

    bool isActive() const {
        return currentAmount > 0.004f || targetAmount > 0.004f || appliedToMorph;
    }
};

// Adds an internal climax inflation impulse (stacks across multiple orgasms up to a safe cap).
inline void triggerInflation(InflationState& st, float strength, float durationSec) {
    const float str = std::clamp(strength, 0.0f, 2.0f);
    if (str <= 0.01f) return;
    st.stackCount   = std::min(5, st.stackCount + 1);
    const float add = (st.stackCount == 1 ? 0.52f : 0.34f) * str;
    const float cap = std::clamp(1.35f * str, 0.35f, 1.75f);
    st.targetAmount = std::min(cap, std::max(st.currentAmount, st.targetAmount) + add);
    st.holdTimerSec = 10.0f;  // hold peak fullness for 10s before gradual deflation
    st.durationSec  = std::clamp(durationSec, 20.0f, 600.0f);
}

// Steps inflation ease-in (2.8s) -> brief peak hold -> gradual smooth deflation back to 0.
inline void stepInflation(InflationState& st, float dtSec) {
    if (dtSec <= 0.0f) return;
    const float dt = std::min(dtSec, 0.25f);

    if (st.currentAmount < st.targetAmount) {
        // Smooth ease-in during climax (~1.4s time constant -> ~95% in ~3.5s)
        const float alpha = 1.0f - std::exp(-dt / 1.35f);
        st.currentAmount += (st.targetAmount - st.currentAmount) * alpha;
        if (st.targetAmount - st.currentAmount < 0.008f) {
            st.currentAmount = st.targetAmount;
        }
        return;
    }

    if (st.holdTimerSec > 0.0f) {
        st.holdTimerSec = std::max(0.0f, st.holdTimerSec - dt);
        return;
    }

    if (st.currentAmount > 0.0f) {
        const float dur = std::max(20.0f, st.durationSec);
        const float rate = std::max(0.003f, 1.0f / dur);
        st.currentAmount = std::max(0.0f, st.currentAmount - rate * dt);
        st.targetAmount  = st.currentAmount;
        if (st.currentAmount <= 0.004f) {
            st.currentAmount = 0.0f;
            st.targetAmount  = 0.0f;
            st.stackCount    = 0;
        }
    }
}

struct BellyMorphDeltas {
    float bellyRoundDelta = 0.0f;  // channel 10 (belly_round: 0xA1AEDE2Au)
    float bellyFatDelta   = 0.0f;  // channel 8  (belly_fat:   0xEFC858C0u / 0x74A5940Eu)
};

// Converts current inflation amount into subtle, anatomically natural CrExpressions deltas.
inline BellyMorphDeltas computeInflationMorphs(float currentAmount) {
    const float a = std::clamp(currentAmount, 0.0f, 1.75f);
    BellyMorphDeltas d{};
    d.bellyRoundDelta = std::clamp(a * 0.92f, 0.0f, 1.65f);
    d.bellyFatDelta   = std::clamp(a * 0.30f, 0.0f, 0.65f);
    return d;
}

}  // namespace ostim::phys

// ============================================================================
//  GTA VI Runtime Physiology Driver (scriptMain fiber only!)
//  Excluded in pure unit tests via -DOSTIM_PHYS_PURE_ONLY.
// ============================================================================
#ifndef OSTIM_PHYS_PURE_ONLY

#include "config.h"
#include "natives.h"
#include "ppa_engine.h"
#include "undress_metaped.h"

namespace ostim::phys_rt {

struct ClimaxEventInfo {
    int         actorIdx        = -1;
    Ped         actorPed{};
    bool        actorIsFemale   = false;
    int         partnerIdx      = -1;
    Ped         partnerPed{};
    uint8_t     penisTargetMode = 0;
    bool        isPullout       = false;
    bool        isFacialTagged  = false;
    bool        isChestTagged   = false;
    bool        isBackTagged    = false;
    bool        isThighTagged   = false;
    bool        partnerOral     = false;
    float       climaxDurSec    = 5.0f;
};

struct ActiveActorPhysInput {
    int   slotIdx       = 0;
    Ped   ped{};
    bool  isFemale      = true;
    bool  isClimaxing   = false;
    bool  isAfterglow   = false;
    bool  isIdlePose    = false;
    float excitement01  = 0.0f;
    float stamina01     = 1.0f;
    float displaySpeed  = 1.0f;
};

class PhysiologyDriver {
public:
    static constexpr int kBellyFatChannelIdx   = 8;
    static constexpr int kBellyRoundChannelIdx = 10;

    struct PedPhysRecord {
        Ped                        ped{};
        phys::PedCumState          cum{};
        phys::SweatBlushState      sb{};
        phys::InflationState       infl{};
        float                      waterCheckAccum = 0.0f;
        float                      lastRoundDelta  = 0.0f;
        float                      lastFatDelta    = 0.0f;
    };

    static uint64_t pedKey(Ped p) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(p.a)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(p.b));
    }

    void applyConfig(const OStimConfig& cfg) {
        cfgEnableCumEffects_     = cfg.enableCumEffects;
        cfgEnableCumDecals_      = cfg.enableCumDecals;
        cfgCumStrength_          = std::clamp(cfg.cumStrength, 0.0f, 2.0f);
        cfgCumDurationSec_       = std::clamp(cfg.cumDurationSec, 30.0f, 600.0f);
        cfgEnableSweat_          = cfg.enableSweat;
        cfgSweatStrength_        = std::clamp(cfg.sweatStrength, 0.0f, 2.0f);
        cfgEnableBlush_          = cfg.enableBlush;
        cfgBlushStrength_        = std::clamp(cfg.blushStrength, 0.0f, 2.0f);
        cfgEnableInflation_      = cfg.enableInflation;
        cfgInflationStrength_    = std::clamp(cfg.inflationStrength, 0.0f, 2.0f);
        cfgInflationDurationSec_ = std::clamp(cfg.inflationDurationSec, 20.0f, 600.0f);
    }

    // Called on scriptMain when an actor triggers climax in OStimThread.
    void onClimaxEvent(const ClimaxEventInfo& ev,
                       const Vector3* partnerFacePos = nullptr,
                       const Vector3* partnerTorsoPos = nullptr,
                       const Vector3* partnerPelvisPos = nullptr) {
        logNativeSupportOnce();
        if (!ev.actorPed.valid()) return;

        // Ensure emitter ped is tracked for sweat/blush climax spike
        PedPhysRecord& emitterRec = getOrCreate(ev.actorPed);
        emitterRec.ped = ev.actorPed;

        // Female climax: extra sweat/blush surge (OCum spurts apply to male emitters)
        if (ev.actorIsFemale) {
            return;
        }
        if (!cfgEnableCumEffects_ && !cfgEnableCumDecals_ && !cfgEnableInflation_) return;

        // Gather live MH_C_PenisTip pose from PPA telemetry (fallback to actor entity coords)
        ppa::PenisTipTelemetry tip{};
        const bool hasTip = (ev.actorIdx >= 0 && ev.actorIdx < ppa::kMaxActors) &&
                            ppa::readPenisTip(ev.actorIdx, tip);
        const Vector3 origin = hasTip
                                   ? Vector3{tip.tipPos[0], tip.tipPos[1], tip.tipPos[2]}
                                   : nat::getEntityCoords(ev.actorPed);

        auto dist3 = [](Vector3 a, Vector3 b) {
            const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };

        phys::CumContextInput cin{};
        cin.penisTargetMode   = ev.penisTargetMode;
        cin.isPullout         = ev.isPullout;
        cin.isFacialTagged    = ev.isFacialTagged;
        cin.isChestTagged     = ev.isChestTagged;
        cin.isBackTagged      = ev.isBackTagged;
        cin.isThighTagged     = ev.isThighTagged;
        cin.partnerGivingOral = ev.partnerOral;
        cin.hasPartner        = ev.partnerPed.valid() && nat::doesEntityExist(ev.partnerPed);
        cin.depth01           = hasTip ? tip.depth01 : 0.0f;

        if (cin.hasPartner) {
            const Vector3 pBase = nat::getEntityCoords(ev.partnerPed);
            cin.distToPartnerFace   = dist3(origin, partnerFacePos   ? *partnerFacePos   : Vector3{pBase.x, pBase.y, pBase.z + 0.62f});
            cin.distToPartnerTorso  = dist3(origin, partnerTorsoPos  ? *partnerTorsoPos  : Vector3{pBase.x, pBase.y, pBase.z + 0.24f});
            cin.distToPartnerPelvis = dist3(origin, partnerPelvisPos ? *partnerPelvisPos : pBase);
        }

        const phys::CumContext ctx = phys::classifyCumContext(cin);
        if (ev.actorIdx >= 0 && ev.actorIdx < ppa::kMaxActors) {
            spurts_[ev.actorIdx].start(ctx, ev.partnerIdx, ev.climaxDurSec, cfgCumStrength_);
            spurtEmitterPed_[ev.actorIdx]  = ev.actorPed;
            spurtReceiverPed_[ev.actorIdx] = ev.partnerPed;
        }

        // Pre-request PTFX asset dictionary so it's resident by first spurt
        if (cfgEnableCumEffects_) {
            ensurePtfxAssetRequested();
        }

        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] Physiology climax: actor=%d partner=%d ctx=%u tip=%d depth=%.2f",
                      ev.actorIdx, ev.partnerIdx, static_cast<unsigned>(ctx), hasTip ? 1 : 0, cin.depth01);
        logLine(logBuf);
    }

    // Per-frame tick on scriptMain fiber. Runs BOTH during scenes and post-scene for smooth decay!
    // Returns true if any tracked ped was automatically washed by entering water.
    bool tick(float dtSec, const std::vector<ActiveActorPhysInput>& activeActors,
              bool* outBellyMorphChanged = nullptr, int* outChangedActorSlot = nullptr) {
        if (outBellyMorphChanged) *outBellyMorphChanged = false;
        if (outChangedActorSlot)  *outChangedActorSlot  = -1;
        if (dtSec <= 0.0f) return false;
        const float dt = std::min(dtSec, 0.25f);

        // 1. Advance active OCum climax spurt trackers
        for (int i = 0; i < ppa::kMaxActors; ++i) {
            auto& sp = spurts_[i];
            if (!sp.active) continue;

            ppa::PenisTipTelemetry tip{};
            const bool hasTip = ppa::readPenisTip(i, tip);
            const auto res = sp.step(dt, hasTip ? tip.climaxThrob : 0.0f, hasTip,
                                     hasTip ? tip.depth01 : 0.0f, cfgCumStrength_);

            if (res.firePtfx && cfgEnableCumEffects_ && spurtEmitterPed_[i].valid() &&
                nat::doesEntityExist(spurtEmitterPed_[i])) {
                Vector3 pos{};
                float dir[3] = {0.0f, 1.0f, 0.15f};
                if (hasTip) {
                    pos = Vector3{tip.tipPos[0], tip.tipPos[1], tip.tipPos[2]};
                    dir[0] = tip.tipDir[0];
                    dir[1] = tip.tipDir[1];
                    dir[2] = tip.tipDir[2];
                } else {
                    pos = nat::getEntityCoords(spurtEmitterPed_[i]);
                    const float hdgRad = nat::getEntityHeading(spurtEmitterPed_[i]) * (phys::kPi / 180.0f);
                    dir[0] = -std::sin(hdgRad);
                    dir[1] =  std::cos(hdgRad);
                    dir[2] =  0.22f;
                    pos.x += dir[0] * 0.25f;
                    pos.y += dir[1] * 0.25f;
                    pos.z += 0.10f;
                }
                emitCumPtfxBurst(pos, dir, res.burstScale);
            }

            if (res.applyBodyDecal && cfgEnableCumDecals_ &&
                spurtReceiverPed_[i].valid() && nat::doesEntityExist(spurtReceiverPed_[i])) {
                PedPhysRecord& rec = getOrCreate(spurtReceiverPed_[i]);
                rec.ped = spurtReceiverPed_[i];
                const phys::CumZone z = phys::primaryZoneForContext(sp.context);
                rec.cum.addDeposit(z, 0.65f * cfgCumStrength_, cfgCumDurationSec_);
                // Secondary drip zone for chest/belly or facial
                if (sp.context == phys::CumContext::ChestBelly) {
                    rec.cum.addDeposit(phys::CumZone::Belly, 0.45f * cfgCumStrength_, cfgCumDurationSec_);
                }
                applyPendingCumDecals(rec);
            }

            if (res.applyWorldDecal && cfgEnableCumDecals_ &&
                spurtEmitterPed_[i].valid() && nat::doesEntityExist(spurtEmitterPed_[i])) {
                Vector3 basePos = hasTip
                                      ? Vector3{tip.tipPos[0], tip.tipPos[1], tip.tipPos[2]}
                                      : nat::getEntityCoords(spurtEmitterPed_[i]);
                float gz = basePos.z - 0.90f;
                nat::getGroundZAndNormal(basePos, gz, nullptr);
                spawnGroundCumDecal(Vector3{basePos.x, basePos.y, gz + 0.01f});
            }

            if (res.triggerInflation && cfgEnableInflation_ &&
                spurtReceiverPed_[i].valid() && nat::doesEntityExist(spurtReceiverPed_[i])) {
                PedPhysRecord& rec = getOrCreate(spurtReceiverPed_[i]);
                rec.ped = spurtReceiverPed_[i];
                phys::triggerInflation(rec.infl, cfgInflationStrength_, cfgInflationDurationSec_);
            }
        }

        // 1b. Expire active looped PTFX handles
        for (size_t i = 0; i < loopedPtfx_.size();) {
            loopedPtfx_[i].remSec -= dt;
            if (loopedPtfx_[i].remSec <= 0.0f) {
                nat::stopParticleFxLooped(loopedPtfx_[i].handle);
                loopedPtfx_.erase(loopedPtfx_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        // 2. Register active scene actors into records map & build quick lookup
        std::unordered_map<uint64_t, size_t> activeLookup;
        activeLookup.reserve(activeActors.size());
        for (size_t i = 0; i < activeActors.size(); ++i) {
            if (!activeActors[i].ped.valid() || !nat::doesEntityExist(activeActors[i].ped)) continue;
            const uint64_t key = pedKey(activeActors[i].ped);
            activeLookup[key] = i;
            if (cfgEnableSweat_ || cfgEnableBlush_) {
                PedPhysRecord& rec = getOrCreate(activeActors[i].ped);
                rec.ped = activeActors[i].ped;
            }
        }

        // 3. Step sweat, blush, cum drying, water wash & belly inflation for all tracked peds
        bool anyWaterWashed = false;
        std::vector<uint64_t> toErase;
        for (auto& kv : records_) {
            PedPhysRecord& rec = kv.second;
            if (!rec.ped.valid() || !nat::doesEntityExist(rec.ped)) {
                clearTransientBodyMorphOffset(rec.ped, kBellyRoundChannelIdx);
                clearTransientBodyMorphOffset(rec.ped, kBellyFatChannelIdx);
                toErase.push_back(kv.first);
                continue;
            }

            const auto actIt = activeLookup.find(kv.first);
            const bool inScene = (actIt != activeLookup.end());

            // Check water wash every 0.5s when ped has stains or sweat
            rec.waterCheckAccum += dt;
            bool inWater = false;
            if (rec.waterCheckAccum >= 0.50f) {
                rec.waterCheckAccum = 0.0f;
                inWater = nat::isEntityInWater(rec.ped);
                if (inWater && rec.cum.hasAny()) {
                    clearPedCumDecals(rec);
                    anyWaterWashed = true;
                }
            }

            // Sweat & Blush step
            phys::SweatBlushInput sbi{};
            sbi.inScene       = inScene;
            sbi.sweatEnabled  = cfgEnableSweat_;
            sbi.sweatStrength = cfgSweatStrength_;
            sbi.blushEnabled  = cfgEnableBlush_;
            sbi.blushStrength = cfgBlushStrength_;
            if (inScene) {
                const auto& a    = activeActors[actIt->second];
                sbi.isClimaxing  = a.isClimaxing;
                sbi.isAfterglow  = a.isAfterglow;
                sbi.isIdlePose   = a.isIdlePose;
                sbi.excitement01 = a.excitement01;
                sbi.stamina01    = a.stamina01;
                sbi.displaySpeed = a.displaySpeed;
            }
            phys::stepSweatBlush(rec.sb, sbi, dt);
            applySweatAndBlushNatives(rec, inWater);

            // Cum drying decay
            if (rec.cum.tickDecay(dt)) {
                clearPedCumDecals(rec);
            }

            // OInflation step & CrExpressions belly morph application
            if (!cfgEnableInflation_ && rec.infl.isActive()) {
                rec.infl.reset();
            } else {
                phys::stepInflation(rec.infl, dt);
            }
            const auto deltas = phys::computeInflationMorphs(rec.infl.currentAmount);
            const bool morphChanged =
                (std::fabs(deltas.bellyRoundDelta - rec.lastRoundDelta) > 0.015f) ||
                (std::fabs(deltas.bellyFatDelta - rec.lastFatDelta) > 0.010f) ||
                (rec.infl.appliedToMorph && deltas.bellyRoundDelta <= 0.004f);

            if (morphChanged) {
                if (deltas.bellyRoundDelta > 0.004f || deltas.bellyFatDelta > 0.004f) {
                    setTransientBodyMorphOffset(rec.ped, kBellyRoundChannelIdx, deltas.bellyRoundDelta);
                    setTransientBodyMorphOffset(rec.ped, kBellyFatChannelIdx,   deltas.bellyFatDelta);
                    rec.infl.appliedToMorph = true;
                } else {
                    clearTransientBodyMorphOffset(rec.ped, kBellyRoundChannelIdx);
                    clearTransientBodyMorphOffset(rec.ped, kBellyFatChannelIdx);
                    rec.infl.appliedToMorph = false;
                }
                rec.lastRoundDelta = deltas.bellyRoundDelta;
                rec.lastFatDelta   = deltas.bellyFatDelta;
                if (outBellyMorphChanged) *outBellyMorphChanged = true;
                if (outChangedActorSlot && inScene) {
                    *outChangedActorSlot = activeActors[actIt->second].slotIdx;
                }
            }

            // Prune completely cooled/clean post-scene peds
            if (!inScene && !rec.cum.hasAny() && !rec.sb.isActive() && !rec.infl.isActive()) {
                toErase.push_back(kv.first);
            }
        }

        for (uint64_t k : toErase) {
            records_.erase(k);
        }

        // Expire old world decals
        for (size_t i = 0; i < worldDecals_.size();) {
            worldDecals_[i].remSec -= dt;
            if (worldDecals_[i].remSec <= 0.0f) {
                nat::removeWorldDecal(worldDecals_[i].handle);
                worldDecals_.erase(worldDecals_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        return anyWaterWashed;
    }

    // Manual cleanliness action: washes cum decals, sweat, blush, belly inflation, dirt & blood.
    int cleanPed(Ped ped, bool resetInflation = true) {
        if (!ped.valid() || !nat::doesEntityExist(ped)) return 0;
        nat::clearPedEnvDirt(ped);
        nat::clearPedBloodDamage(ped);
        nat::setPedSweat(ped, 0.0f);
        nat::clearPedWetness(ped);
        nat::setPedHeadOverlay(ped, 5 /*Blush*/, 255 /*None*/, 0.0f);

        auto it = records_.find(pedKey(ped));
        if (it != records_.end()) {
            clearPedCumDecals(it->second);
            it->second.sb.reset();
            if (resetInflation) {
                it->second.infl.reset();
                it->second.lastRoundDelta = 0.0f;
                it->second.lastFatDelta   = 0.0f;
                clearTransientBodyMorphOffset(ped, kBellyRoundChannelIdx);
                clearTransientBodyMorphOffset(ped, kBellyFatChannelIdx);
            }
        } else if (resetInflation) {
            clearTransientBodyMorphOffset(ped, kBellyRoundChannelIdx);
            clearTransientBodyMorphOffset(ped, kBellyFatChannelIdx);
        }
        return 1;
    }

    void cleanAllTracked(bool resetInflation = true) {
        for (auto& kv : records_) {
            if (kv.second.ped.valid() && nat::doesEntityExist(kv.second.ped)) {
                cleanPed(kv.second.ped, resetInflation);
            }
        }
        for (const auto& wd : worldDecals_) {
            nat::removeWorldDecal(wd.handle);
        }
        worldDecals_.clear();
        for (const auto& lp : loopedPtfx_) {
            nat::stopParticleFxLooped(lp.handle);
        }
        loopedPtfx_.clear();
        for (auto& sp : spurts_) sp.stop();
        if (resetInflation) {
            records_.clear();
        }
    }

    void onSceneEnded() {
        for (auto& sp : spurts_) sp.stop();
        // Deliberately keep records_ alive so sweat, blush, cum stains & belly inflation
        // naturally linger and decay post-scene!
    }

    void shutdown() {
        cleanAllTracked(true);
        records_.clear();
    }

    // Query current actor physiology values (for UI/HUD feedback if needed)
    void queryPedStats(Ped ped, float& outSweat01, float& outBlush01,
                       float& outInflation01, int& outCumLayers) const {
        outSweat01 = outBlush01 = outInflation01 = 0.0f;
        outCumLayers = 0;
        auto it = records_.find(pedKey(ped));
        if (it == records_.end()) return;
        outSweat01     = it->second.sb.sweat01;
        outBlush01     = it->second.sb.blush01;
        outInflation01 = std::clamp(it->second.infl.currentAmount, 0.0f, 1.0f);
        outCumLayers   = it->second.cum.totalLayers();
    }

private:
    struct WorldDecalEntry {
        int   handle = 0;
        float remSec = 0.0f;
    };
    struct LoopedPtfxEntry {
        int      handle = 0;
        float    remSec = 0.0f;
        uint64_t pedKey = 0;  // 0 = transient burst, non-zero = persistent skin drip on ped
    };

    // Verified GTA VI 1.0.2.1 PTFX asset hashes from data.rpf/ptfxassetinfo + fxlists.rpf:
    static constexpr uint32_t kPtfxAssetCodeCore  = 0xC0FE6B9Au;  // code_core (water_splash_obj_*, ped_blood_drips)
    static constexpr uint32_t kPtfxAssetSubstance = 0x20D7C96Eu;  // anm_csc_eco_monk_substance_{throw_splash,contact_splash,drips}
    static constexpr uint32_t kPtfxAssetSaliva    = 0x2448F191u;  // anm_css_rmbdp_saliva_spit (squirt + drops)

    bool  cfgEnableCumEffects_     = true;
    bool  cfgEnableCumDecals_      = true;
    float cfgCumStrength_          = 1.0f;
    float cfgCumDurationSec_       = 180.0f;
    bool  cfgEnableSweat_          = true;
    float cfgSweatStrength_        = 1.0f;
    bool  cfgEnableBlush_          = true;
    float cfgBlushStrength_        = 1.0f;
    bool  cfgEnableInflation_      = true;
    float cfgInflationStrength_    = 1.0f;
    float cfgInflationDurationSec_ = 120.0f;

    bool  loggedNativeSupport_     = false;
    bool  ptfxRequested_           = false;

    phys::ClimaxSpurtTracker              spurts_[ppa::kMaxActors]{};
    Ped                                   spurtEmitterPed_[ppa::kMaxActors]{};
    Ped                                   spurtReceiverPed_[ppa::kMaxActors]{};
    std::unordered_map<uint64_t, PedPhysRecord> records_;
    std::vector<WorldDecalEntry>          worldDecals_;
    std::vector<LoopedPtfxEntry>          loopedPtfx_;

    PedPhysRecord& getOrCreate(Ped ped) {
        return records_[pedKey(ped)];
    }

    void logNativeSupportOnce() {
        if (loggedNativeSupport_) return;
        loggedNativeSupport_ = true;
        const auto sup = nat::queryPhysiologyNativeSupport();
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "[OStimGTA] Physiology natives: sweat=%d wetness=%d water=%d ptfx=%d pedDecal=%d worldDecal=%d blush=%d",
                      sup.sweat ? 1 : 0, sup.wetness ? 1 : 0, sup.water ? 1 : 0,
                      sup.ptfx ? 1 : 0, sup.pedDecal ? 1 : 0, sup.worldDecal ? 1 : 0,
                      sup.blush ? 1 : 0);
        logLine(buf);
        if (cfgEnableCumEffects_ && sup.ptfx) {
            ensurePtfxAssetRequested();
        }
    }

    void ensurePtfxAssetRequested() {
        if (ptfxRequested_) return;
        ptfxRequested_ = true;
        nat::requestNamedPtfxAssetHash(kPtfxAssetSaliva);
        nat::requestNamedPtfxAssetHash(kPtfxAssetSubstance);
        nat::requestNamedPtfxAssetHash(kPtfxAssetCodeCore);
    }

    void emitCumPtfxBurst(Vector3 pos, const float dir[3], float scale) {
        ensurePtfxAssetRequested();
        float rotDeg[3] = {};
        phys::dirToEulerDeg(dir, rotDeg);
        const Vector3 rot{rotDeg[0], rotDeg[1], rotDeg[2]};

        const bool salivaReady    = nat::hasNamedPtfxAssetLoadedHash(kPtfxAssetSaliva);
        const bool substanceReady = nat::hasNamedPtfxAssetLoadedHash(kPtfxAssetSubstance);
        const bool codeCoreReady  = nat::hasNamedPtfxAssetLoadedHash(kPtfxAssetCodeCore);
        const char* usedFx        = "none";
        int loopedHandle          = 0;
        float usedScale           = 0.0f;

        // Stop previous transient burst handles (keep persistent skin-drip handles with pedKey != 0)
        for (size_t i = 0; i < loopedPtfx_.size();) {
            if (loopedPtfx_[i].pedKey == 0) {
                nat::stopParticleFxLooped(loopedPtfx_[i].handle);
                loopedPtfx_.erase(loopedPtfx_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        // Use _START_PTFX_LOOPED_AT_COORD (verified visible in GTA VI 1.0.2.1; non-looped renders invisibly).
        // Priority 1: Viscous liquid splash (anm_csc_eco_monk_substance_throw_splash)
        if (substanceReady) {
            usedScale = std::clamp(scale * 0.95f, 0.55f, 1.25f);
            nat::useParticleFxAssetHash(kPtfxAssetSubstance);
            loopedHandle = nat::startParticleFxLoopedAtCoord(
                "anm_csc_eco_monk_substance_throw_splash", pos, rot, usedScale, false, false, false);
            if (loopedHandle > 0) {
                usedFx = "looped:substance:throw_splash";
            }
        }
        // Priority 2: Saliva spit squirt + droplets (anm_css_rmbdp_saliva_spit)
        if (loopedHandle <= 0 && salivaReady) {
            usedScale = std::clamp(scale * 1.85f, 1.15f, 2.40f);
            nat::useParticleFxAssetHash(kPtfxAssetSaliva);
            loopedHandle = nat::startParticleFxLoopedAtCoord(
                "anm_css_rmbdp_saliva_spit", pos, rot, usedScale, false, false, false);
            if (loopedHandle > 0) {
                usedFx = "looped:saliva:spit";
            }
        }
        // Note: code_core:water_cannon_jet renders as a rigid horizontal laser rod and
        // code_core:water_cannon_spray expands into a 3m opaque grey fog cloud even at scale=0.09,
        // so we intentionally do NOT fall back to either fire-truck water cannon effect.
        if (loopedHandle > 0) {
            nat::setParticleFxLoopedColour(loopedHandle, 1.00f, 0.99f, 0.96f);
            nat::setParticleFxLoopedAlpha(loopedHandle, 0.98f);
            loopedPtfx_.push_back(LoopedPtfxEntry{loopedHandle, 0.42f, 0});
        }

        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "[OStimGTA] Physiology PTFX burst: sal=%d sub=%d cc=%d h=%d fx='%s' pos=(%.2f,%.2f,%.2f) scale=%.2f",
                      salivaReady ? 1 : 0, substanceReady ? 1 : 0, codeCoreReady ? 1 : 0,
                      loopedHandle, usedFx, pos.x, pos.y, pos.z, usedScale);
        logLine(buf);
    }

    void applyPendingCumDecals(PedPhysRecord& rec) {
        if (!rec.ped.valid() || !nat::doesEntityExist(rec.ped)) return;
        ensurePtfxAssetRequested();

        // Map CumZone -> GTA VI bone name (for GET_ENTITY_BONE_INDEX_BY_NAME), fallback bone ID & offset
        static constexpr struct BoneZoneMap {
            const char* boneName;
            int         boneId;
            float       ox, oy, oz;
            float       dripScale;
            float       worldZOff;
        } kBoneZones[static_cast<size_t>(phys::CumZone::COUNT)] = {
            {"SKEL_Head",    31086, 0.04f,  0.10f, 0.00f, 1.15f,  0.58f},  // Face (cheeks/mouth/chin)
            {"SKEL_Spine3",  24818, 0.00f,  0.13f, 0.02f, 1.25f,  0.34f},  // Chest
            {"SKEL_Spine1",  24816, 0.00f,  0.13f, 0.00f, 1.25f,  0.14f},  // Belly
            {"SKEL_Spine2",  24817, 0.00f, -0.13f, 0.00f, 1.25f,  0.22f},  // Back
            {"SKEL_L_Thigh", 58271, 0.02f,  0.09f, 0.00f, 1.10f, -0.25f},  // Thighs
            {"SKEL_Pelvis",  11816, 0.00f,  0.10f, -0.02f, 1.10f, -0.05f}, // Pelvis
        };

        const uint64_t pk         = pedKey(rec.ped);
        const bool substanceReady = nat::hasNamedPtfxAssetLoadedHash(kPtfxAssetSubstance);
        const bool codeCoreReady  = nat::hasNamedPtfxAssetLoadedHash(kPtfxAssetCodeCore);

        bool appliedAny = false;
        for (size_t i = 0; i < static_cast<size_t>(phys::CumZone::COUNT); ++i) {
            if (!rec.cum.dirtyDecalApply[i]) continue;
            rec.cum.dirtyDecalApply[i] = false;
            appliedAny = true;

            const auto& bm = kBoneZones[i];
            const auto& zl = rec.cum.zones[i];
            int boneIdx = nat::getEntityBoneIndexByName(rec.ped, bm.boneName);
            if (boneIdx < 0) boneIdx = nat::getPedBoneIndex(rec.ped, bm.boneId);

            const Vector3 off{bm.ox, bm.oy, bm.oz};
            const Vector3 rot{0.0f, 0.0f, 0.0f};
            const float layerMult = 0.90f + 0.18f * static_cast<float>(zl.layers);

            // Replace any prior drip emitter on this ped so we don't stack unbounded handles
            for (size_t j = 0; j < loopedPtfx_.size();) {
                if (loopedPtfx_[j].pedKey == pk) {
                    nat::stopParticleFxLooped(loopedPtfx_[j].handle);
                    loopedPtfx_.erase(loopedPtfx_.begin() + static_cast<ptrdiff_t>(j));
                } else {
                    ++j;
                }
            }

            int dripH = 0;
            const char* dripFx = "none";
            if (boneIdx >= 0) {
                // Attach persistent looped white drips directly to the target skin bone
                if (substanceReady) {
                    nat::useParticleFxAssetHash(kPtfxAssetSubstance);
                    dripH = nat::startParticleFxLoopedOnEntityBone(
                        "anm_csc_eco_monk_substance_drips",
                        rec.ped, boneIdx, off, rot, bm.dripScale * layerMult);
                    if (dripH > 0) dripFx = "bone:substance:drips";
                }
                if (dripH <= 0 && codeCoreReady) {
                    nat::useParticleFxAssetHash(kPtfxAssetCodeCore);
                    dripH = nat::startParticleFxLoopedOnEntityBone(
                        "ped_blood_drips",
                        rec.ped, boneIdx, off, rot, bm.dripScale * layerMult);
                    if (dripH > 0) dripFx = "bone:code_core:ped_blood_drips";
                }
            } else {
                // World-coord fallback if bone index didn't resolve
                Vector3 wp = nat::getEntityCoords(rec.ped);
                wp.z += bm.worldZOff;
                if (substanceReady) {
                    nat::useParticleFxAssetHash(kPtfxAssetSubstance);
                    dripH = nat::startParticleFxLoopedAtCoord(
                        "anm_csc_eco_monk_substance_drips", wp, rot, bm.dripScale * layerMult);
                    if (dripH > 0) dripFx = "coord:substance:drips";
                }
                if (dripH <= 0 && codeCoreReady) {
                    nat::useParticleFxAssetHash(kPtfxAssetCodeCore);
                    dripH = nat::startParticleFxLoopedAtCoord(
                        "ped_blood_drips", wp, rot, bm.dripScale * layerMult);
                    if (dripH > 0) dripFx = "coord:code_core:ped_blood_drips";
                }
            }

            if (dripH > 0) {
                nat::setParticleFxLoopedColour(dripH, 1.00f, 0.99f, 0.97f);
                nat::setParticleFxLoopedAlpha(dripH, 0.98f);
                const float persistSec = std::clamp(cfgCumDurationSec_, 15.0f, 60.0f);
                loopedPtfx_.push_back(LoopedPtfxEntry{dripH, persistSec, pk});
            }

            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "[OStimGTA] Physiology skin drip: zone=%zu bone=%d h=%d fx='%s' scale=%.2f",
                          i, boneIdx, dripH, dripFx, bm.dripScale * layerMult);
            logLine(buf);
        }

        // 3. Boost visible wet skin sheen on the receiver (cleared cleanly by CLEAN_ACTORS / water wash)
        if (appliedAny) {
            nat::setPedSweat(rec.ped, 95.0f);
            nat::setPedWetnessHeight(rec.ped, 1.0f);
            nat::setPedWetnessAmount(rec.ped, 0.92f);
            nat::startPedWetnessEffect(rec.ped);
            rec.sb.appliedWetness   = true;
            rec.sb.lastAppliedSweat = 0.95f;
        }
    }

    void clearPedCumDecals(PedPhysRecord& rec) {
        const uint64_t pk = pedKey(rec.ped);
        for (size_t i = 0; i < loopedPtfx_.size();) {
            if (loopedPtfx_[i].pedKey == pk) {
                nat::stopParticleFxLooped(loopedPtfx_[i].handle);
                loopedPtfx_.erase(loopedPtfx_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        if (rec.ped.valid() && nat::doesEntityExist(rec.ped)) {
            for (int z = 0; z <= 5; ++z) {
                nat::clearPedDamageDecalByZone(rec.ped, z, "splash");
            }
        }
        rec.cum.clearAll();
    }

    void spawnGroundCumDecal(Vector3 pos) {
        const int h = nat::addWorldDecal(
            1010 /*splatter*/, pos,
            Vector3{0.0f, 0.0f, -1.0f}, Vector3{1.0f, 0.0f, 0.0f},
            0.22f * cfgCumStrength_, 0.22f * cfgCumStrength_,
            0.96f, 0.95f, 0.92f, 0.85f, cfgCumDurationSec_);
        if (h > 0) {
            if (worldDecals_.size() >= 24) {
                nat::removeWorldDecal(worldDecals_.front().handle);
                worldDecals_.erase(worldDecals_.begin());
            }
            worldDecals_.push_back(WorldDecalEntry{h, cfgCumDurationSec_});
        }
    }

    void applySweatAndBlushNatives(PedPhysRecord& rec, bool inWater) {
        logNativeSupportOnce();

        // Sweat & Wetness specular
        if (rec.sb.sweat01 > 0.02f) {
            if (std::fabs(rec.sb.sweat01 - rec.sb.lastAppliedSweat) > 0.02f || !rec.sb.appliedWetness) {
                nat::setPedSweat(rec.ped, rec.sb.sweat01 * 100.0f);
                if (!inWater) {
                    const float wetH = phys::computeWetnessHeight(rec.sb.sweat01);
                    if (wetH > -0.90f) {
                        nat::setPedWetnessHeight(rec.ped, wetH);
                        rec.sb.appliedWetness = true;
                    }
                }
                rec.sb.lastAppliedSweat = rec.sb.sweat01;
            }
            if (!inWater && rec.sb.appliedWetness && rec.sb.sweat01 > 0.14f) {
                nat::setPedWetnessEnabledThisFrame(rec.ped);
            }
        } else if (rec.sb.appliedWetness || rec.sb.lastAppliedSweat > 0.0f) {
            nat::setPedSweat(rec.ped, 0.0f);
            if (!inWater) nat::clearPedWetness(rec.ped);
            rec.sb.appliedWetness   = false;
            rec.sb.lastAppliedSweat = 0.0f;
        }

        // Facial Blush overlay (RAGE head overlay 5 = Blush, colorType 2 = Makeup, rosy tint 25)
        if (rec.sb.blush01 > 0.02f) {
            if (std::fabs(rec.sb.blush01 - rec.sb.lastAppliedBlush) > 0.025f || !rec.sb.appliedBlush) {
                if (!rec.sb.appliedBlush) {
                    nat::setPedHeadOverlayColor(rec.ped, 5, 2, 25, 25);
                }
                nat::setPedHeadOverlay(rec.ped, 5, 0, std::clamp(rec.sb.blush01 * 0.72f, 0.0f, 0.85f));
                rec.sb.appliedBlush     = true;
                rec.sb.lastAppliedBlush = rec.sb.blush01;
            }
        } else if (rec.sb.appliedBlush) {
            nat::setPedHeadOverlay(rec.ped, 5, 255, 0.0f);
            rec.sb.appliedBlush     = false;
            rec.sb.lastAppliedBlush = 0.0f;
        }
    }
};

}  // namespace ostim::phys_rt

#endif  // OSTIM_PHYS_PURE_ONLY
