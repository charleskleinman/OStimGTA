// src/vsu_undress.h — VSU (Various States of Undress) staged undressing state machine.
//
// Inspired by Skyrim OStim's VSU / progressive undressing:
//   - VsuMode::Off        (0): Classic v5.0.0 behavior (instant full or partial strip on action)
//   - VsuMode::Staged     (1): 3-stage escalation (Outerwear -> Main/Underwear -> Nude + Anatomy)
//                              driven by scene phase (Idle/Foreplay/Oral/Main) & excitement
//   - VsuMode::BottomOnly (2): "Quickie / Pulled-down" mode — keeps torso/outer top clothes on
//                              and strips only lower layers + applies lower anatomy
//   - Optional undress intro delay/cue before stripping each stage (enableUndressAnim)
//
// Standalone unit-testable (zero Windows / RAGE dependencies).
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace ostim::vsu {

enum class VsuMode : uint8_t {
    Off        = 0,  // Classic v5.0.0 (partialUndressing / full strip)
    Staged     = 1,  // Progressive: Stage 1 Outerwear -> Stage 2 Underwear -> Stage 3 Nude
    BottomOnly = 2,  // Quickie: keep top/outerwear, strip lower layers only
};

enum class UndressStage : uint8_t {
    Dressed   = 0,  // Everything worn
    Outerwear = 1,  // Jackets, coats, hoodies, vests, hats, glasses, gloves, belts/holsters removed
    Underwear = 2,  // Shirts, pants, shorts, skirts, dresses, shoes removed (bra & panties remain!)
    Nude      = 3,  // Underwear, lingerie, swimwear removed + matched anatomy equipped
};

struct StageCategoryFlags {
    bool stripHeadgear     = false;  // hats, helmets, masks, glasses
    bool stripHands        = false;  // gloves, arm armor
    bool stripBodyGear     = false;  // belts, holsters, bags, pouches
    bool stripOuterUpper   = false;  // jackets, coats, hoodies, sweatshirts, vests, gilets, armor
    bool stripMidUpper     = false;  // shirts, t-shirts, tanktops, dresses, costumes, basetops
    bool stripUnderUpper   = false;  // bras, bodice, tapes, lingerie, swimsuit
    bool stripMidLower     = false;  // pants, shorts, skirts, leg armor, dresses, costumes, basebottoms
    bool stripUnderLower   = false;  // panties/undies, lingerie, swimsuit
    bool stripFeet         = false;  // shoes, boots, socks
    bool equipUpperAnatomy = false;  // female nipples/areolas
    bool equipLowerAnatomy = false;  // female/male genitals + pubic hair
};

// Maps a VSU stage + bottomOnly flag into the exact garment layer groups to strip and anatomy to equip.
inline StageCategoryFlags computeStageFlags(UndressStage stage, bool bottomOnly) {
    StageCategoryFlags f{};
    const uint8_t s = static_cast<uint8_t>(stage);
    if (s == 0u) return f;

    if (bottomOnly) {
        // Quickie / Pulled-down mode: preserve upper garments, hats, gloves & shoes; strip lower only.
        if (s >= 1u) {
            f.stripBodyGear = true;  // belts, waist holsters, pouches
        }
        if (s >= 2u) {
            f.stripMidLower = true;  // pants, shorts, skirts, basebottoms (dresses handled safely)
        }
        if (s >= 3u) {
            f.stripUnderLower   = true;  // panties / undies / lower swimwear
            f.equipLowerAnatomy = true;
        }
        return f;
    }

    // Full progressive staged undressing
    if (s >= 1u) {
        f.stripHeadgear   = true;
        f.stripHands      = true;
        f.stripBodyGear   = true;
        f.stripOuterUpper = true;
        f.stripFeet       = true;  // shoes/boots/socks off on Stage 1 so casual outfits visibly change
    }
    if (s >= 2u) {
        f.stripMidUpper = true;
        f.stripMidLower = true;
    }
    if (s >= 3u) {
        f.stripUnderUpper   = true;
        f.stripUnderLower   = true;
        f.equipUpperAnatomy = true;
        f.equipLowerAnatomy = true;
    }
    return f;
}

struct VsuSceneSignals {
    bool     autoUndress      = true;
    bool     undressAtStart   = false;
    bool     noStrip          = false;
    bool     isIdlePose       = false;
    bool     isKissing        = false;
    bool     isForeplay       = false;  // non-penetrative intimate touch / cuddling / fondling
    bool     isOral           = false;  // giving or receiving oral
    bool     isSexualAction   = false;  // vaginal / anal / handjob / boobjob / etc.
    bool     wantsTorsoStrip  = false;  // explicit action/slot requires bare torso
    bool     wantsLowerStrip  = false;  // explicit action/slot requires bare lower/genitals
    bool     wantsFullStrip   = false;  // explicit OStimUndress or fullStrip action
    float    excitement       = 0.0f;   // 0..100
    uint8_t  currentStage     = 0;      // current UndressStage (never automatically re-dresses mid-scene)
};

// Computes the target UndressStage for an actor given the current scene signals and VsuMode.
// Monotonic within a scene (never automatically puts clothes back on unless user/annotation redresses).
inline UndressStage computeDesiredStage(VsuMode mode, const VsuSceneSignals& sig) {
    const uint8_t cur = std::min<uint8_t>(sig.currentStage, 3u);
    if (!sig.autoUndress || sig.noStrip || mode == VsuMode::Off) {
        return static_cast<UndressStage>(cur);
    }

    uint8_t target = cur;

    if (mode == VsuMode::BottomOnly) {
        // Quickie mode: stay dressed in idle; strip waist/outer on foreplay; strip pants+undies for oral/sex
        if (sig.undressAtStart) {
            target = std::max<uint8_t>(target, 2u);
        }
        if (sig.isKissing || sig.isForeplay || sig.excitement >= 12.0f) {
            target = std::max<uint8_t>(target, 1u);
        }
        if (sig.excitement >= 28.0f || sig.wantsLowerStrip) {
            target = std::max<uint8_t>(target, 2u);
        }
        if (sig.isOral || sig.isSexualAction || sig.wantsLowerStrip || sig.wantsFullStrip || sig.excitement >= 48.0f) {
            target = std::max<uint8_t>(target, 3u);
        }
        return static_cast<UndressStage>(std::min<uint8_t>(target, 3u));
    }

    // VsuMode::Staged — progressive Outerwear -> Underwear -> Nude
    if (sig.undressAtStart) {
        // With VSU enabled, undressAtStart removes outerwear immediately so the scene starts relaxed,
        // rather than snapping straight to fully naked on frame 0.
        target = std::max<uint8_t>(target, 1u);
    }

    // Stage 1 (Outerwear): any non-idle interaction, kissing, foreplay, or mild arousal (>= 8%)
    if (sig.isKissing || sig.isForeplay || !sig.isIdlePose || sig.excitement >= 8.0f) {
        target = std::max<uint8_t>(target, 1u);
    }

    // Stage 2 (Underwear): escalated foreplay, torso exposure request, or excitement >= 26%
    if (sig.isForeplay || sig.wantsTorsoStrip || sig.excitement >= 26.0f) {
        target = std::max<uint8_t>(target, 2u);
    }

    // Stage 3 (Nude + Anatomy): oral, penetrative/sexual action, lower strip requirement, full strip, or excitement >= 52%
    if (sig.isOral || sig.isSexualAction || sig.wantsLowerStrip || sig.wantsFullStrip || sig.excitement >= 52.0f) {
        target = std::max<uint8_t>(target, 3u);
    }

    return static_cast<UndressStage>(std::min<uint8_t>(target, 3u));
}

// Per-actor staged undress timer controller (handles optional undress intro cue delay between stages).
struct ActorVsuController {
    uint8_t currentStage  = 0;
    uint8_t pendingStage  = 0;
    float   stepDelaySec  = 0.0f;
    bool    introCueFired = false;

    void reset() {
        currentStage  = 0;
        pendingStage  = 0;
        stepDelaySec  = 0.0f;
        introCueFired = false;
    }

    // Schedules escalation to desiredStage.
    // Returns true if an immediate intro cue should be played (when enableUndressAnim is on).
    bool requestStage(UndressStage desired, bool enableUndressAnim, bool urgentImmediate) {
        const uint8_t d = static_cast<uint8_t>(desired);
        if (d <= currentStage) return false;
        if (d <= pendingStage) return false;

        pendingStage = d;
        if (!enableUndressAnim || urgentImmediate) {
            stepDelaySec  = 0.0f;
            introCueFired = false;
            return false;
        }
        // Gentle 0.40s undress intro beat before clothing pops off (gives space for cue/motion)
        stepDelaySec  = 0.40f;
        introCueFired = true;
        return true;
    }

    // Advances timer by dtSec. When ready to strip a stage, writes outStageToApply and returns true.
    // If jumping multiple stages with enableUndressAnim, steps one layer at a time (0.45s cadence)
    // unless immediate jump is needed.
    bool tick(float dtSec, bool enableUndressAnim, UndressStage& outStageToApply) {
        if (pendingStage <= currentStage) return false;
        if (stepDelaySec > 0.0f) {
            stepDelaySec = std::max(0.0f, stepDelaySec - std::max(0.0f, dtSec));
            if (stepDelaySec > 0.0f) return false;
        }
        if (enableUndressAnim && (pendingStage > currentStage + 1u)) {
            currentStage = static_cast<uint8_t>(currentStage + 1u);
            stepDelaySec = 0.45f;
        } else {
            currentStage = pendingStage;
            stepDelaySec = 0.0f;
        }
        outStageToApply = static_cast<UndressStage>(currentStage);
        return true;
    }
};

// Maps a VSU stage to equivalent Skyrim slot bitmask bits so downstream checks
// (e.g. skeleton_engine lowerUndressed erection gate) stay 100% consistent.
inline uint32_t stageToEquivalentMask(UndressStage stage, bool bottomOnly) {
    constexpr uint32_t kHeadBit  = (1u << (30 - 30)) | (1u << (31 - 30));
    constexpr uint32_t kTorsoBit = (1u << (32 - 30)) | (1u << (56 - 30));
    constexpr uint32_t kHandsBit = (1u << (33 - 30)) | (1u << (34 - 30));
    constexpr uint32_t kFeetBit  = (1u << (37 - 30)) | (1u << (38 - 30));
    constexpr uint32_t kLowerBit = (1u << (52 - 30)) | (1u << (53 - 30)) | (1u << (54 - 30));

    const uint8_t s = static_cast<uint8_t>(stage);
    if (s == 0u) return 0u;
    if (bottomOnly) {
        return (s >= 3u) ? kLowerBit : 0u;
    }
    uint32_t mask = 0u;
    if (s >= 1u) mask |= (kHeadBit | kHandsBit);
    if (s >= 2u) mask |= kFeetBit;
    if (s >= 3u) mask |= (kTorsoBit | kLowerBit);
    return mask;
}

inline const char* vsuStageShortName(UndressStage s, bool russian) {
    switch (s) {
        case UndressStage::Dressed:   return russian ? "Одет"      : "Dressed";
        case UndressStage::Outerwear: return russian ? "Без верха" : "No Outer";
        case UndressStage::Underwear: return russian ? "В белье"   : "Underwear";
        case UndressStage::Nude:      return russian ? "Раздет"    : "Nude";
        default:                      return russian ? "Одет"      : "Dressed";
    }
}

inline VsuMode clampVsuMode(int raw) {
    if (raw <= 0) return VsuMode::Off;
    if (raw == 1) return VsuMode::Staged;
    return VsuMode::BottomOnly;
}

}  // namespace ostim::vsu
