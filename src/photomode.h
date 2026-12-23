// src/photomode.h — OStimGTA PhotoMode: Freeze-Frame, Depth of Field (DoF),
// Camera Roll (Dutch Angle), Frame-Stepping, and Live Manual Facial Expression Override.
//
// Inspired by OPhotomode / Skyrim PhotoMode addons, engineered cleanly for GTA VI
// (1.0.2.1 / ViceHook) without ever freezing the game engine or camera fiber.
//
// Pure-math core (`ostim::photo_math`) can be compiled standalone with
// `#define OSTIM_PHOTO_MATH_ONLY` for deterministic unit tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ostim {

namespace photo_math {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

static constexpr float kMaxRollDeg     = 45.0f;
static constexpr float kMinDofDist     = 0.25f;
static constexpr float kMaxDofDist     = 18.0f;
static constexpr float kFrameStepSec   = 0.05f;
static constexpr int   kMaxPhotoActors = 8;

inline float clampRollDeg(float deg) {
    return std::isfinite(deg) ? std::clamp(deg, -kMaxRollDeg, kMaxRollDeg) : 0.0f;
}

inline float stepRollDeg(float curDeg, float deltaDeg) {
    return clampRollDeg(curDeg + (std::isfinite(deltaDeg) ? deltaDeg : 0.0f));
}

enum class ManualExprPreset : int {
    Auto      = 0,
    Neutral   = 1,
    Pleasure  = 2,
    Intense   = 3,
    Climax    = 4,
    Ahegao    = 5,
    Afterglow = 6,
    Kiss      = 7,
    OpenMouth = 8,
    Shy       = 9,
    Smile     = 10,
    COUNT     = 11
};

inline ManualExprPreset clampExprPreset(int raw) {
    if (raw < 0 || raw >= static_cast<int>(ManualExprPreset::COUNT)) {
        return ManualExprPreset::Auto;
    }
    return static_cast<ManualExprPreset>(raw);
}

// Pure mapping of PhotoMode facial expression presets to FacialEngine + FaceDriver parameters.
// faceMoodId corresponds directly to face_driver::FaceMood:
//   0=Idle, 1=Slow, 2=Fast, 3=Climax, 4=OralFemaleGiver, 5=OralMaleGiver,
//   6=OralReceiver, 7=Kiss, 8=Afterglow
struct ManualExprMapping {
    bool        isOverride         = false;
    const char* facialToken        = "";
    int         faceMoodId         = 0;
    float       excitement         = 35.0f;
    float       speed              = 1.0f;
    float       oralOpen           = 0.0f;
    float       oralJawExtra       = 0.0f;
    float       climaxProgress01   = -1.0f;
    bool        enableAhegao       = false;
};

inline ManualExprMapping mapManualExpr(ManualExprPreset preset, bool isFemale) {
    ManualExprMapping m{};
    if (preset == ManualExprPreset::Auto) {
        return m;
    }
    m.isOverride = true;
    switch (preset) {
        case ManualExprPreset::Neutral:
            m.facialToken      = "neutral";
            m.faceMoodId       = 0;  // Idle
            m.excitement       = 5.0f;
            m.speed            = 0.6f;
            break;
        case ManualExprPreset::Pleasure:
            m.facialToken      = "pleasure";
            m.faceMoodId       = 1;  // Slow
            m.excitement       = 58.0f;
            m.speed            = 1.1f;
            break;
        case ManualExprPreset::Intense:
            m.facialToken      = "intense";
            m.faceMoodId       = 2;  // Fast
            m.excitement       = 88.0f;
            m.speed            = 2.1f;
            break;
        case ManualExprPreset::Climax:
            m.facialToken      = "climax";
            m.faceMoodId       = 3;  // Climax
            m.excitement       = 100.0f;
            m.speed            = 2.4f;
            m.climaxProgress01 = 0.42f;
            m.enableAhegao     = false;
            break;
        case ManualExprPreset::Ahegao:
            m.facialToken      = "climax";
            m.faceMoodId       = 3;  // Climax + full eye-roll & tongue peek
            m.excitement       = 100.0f;
            m.speed            = 2.5f;
            m.climaxProgress01 = 0.46f;
            m.enableAhegao     = true;
            break;
        case ManualExprPreset::Afterglow:
            m.facialToken      = "afterglow";
            m.faceMoodId       = 8;  // Afterglow
            m.excitement       = 28.0f;
            m.speed            = 0.7f;
            break;
        case ManualExprPreset::Kiss:
            m.facialToken      = "kissing";
            m.faceMoodId       = 7;  // Kiss
            m.excitement       = 48.0f;
            m.speed            = 0.9f;
            break;
        case ManualExprPreset::OpenMouth:
            m.facialToken      = "openmouth";
            m.faceMoodId       = isFemale ? 4 : 5;  // OralFemaleGiver / OralMaleGiver
            m.excitement       = 55.0f;
            m.speed            = 1.1f;
            m.oralOpen         = 1.0f;
            m.oralJawExtra     = isFemale ? 0.92f : 0.38f;
            break;
        case ManualExprPreset::Shy:
            m.facialToken      = "shy";
            m.faceMoodId       = 0;  // Idle soft
            m.excitement       = 22.0f;
            m.speed            = 0.7f;
            break;
        case ManualExprPreset::Smile:
            m.facialToken      = "smile";
            m.faceMoodId       = 1;  // Warm sensual smile
            m.excitement       = 36.0f;
            m.speed            = 0.85f;
            break;
        default:
            m.isOverride = false;
            break;
    }
    return m;
}

struct DofComputed {
    bool  active         = false;
    float focusDist      = 1.6f;
    float nearOutOfFocus = 0.12f;
    float nearInFocus    = 0.90f;
    float farInFocus     = 2.40f;
    float farOutOfFocus  = 6.50f;
    float strength       = 0.0f;
    bool  shallowMode    = false;
};

// Computes physically grounded photographic DoF planes from camera position, focus target,
// aperture blur strength (0..1), and vertical FOV. Guarantees strict monotonic planes and NaN safety.
inline DofComputed computeDofParams(Vec3 camPos,
                                    Vec3 targetPos,
                                    bool hasTarget,
                                    bool enabled,
                                    bool autoFocus,
                                    float manualDist,
                                    float strength01,
                                    float fovDeg) {
    DofComputed out{};
    const float str = std::isfinite(strength01) ? std::clamp(strength01, 0.0f, 1.0f) : 0.0f;
    const float man = std::isfinite(manualDist) ? std::clamp(manualDist, kMinDofDist, kMaxDofDist) : 1.6f;

    float dist = man;
    if (autoFocus && hasTarget &&
        std::isfinite(camPos.x + camPos.y + camPos.z + targetPos.x + targetPos.y + targetPos.z)) {
        const float dx = targetPos.x - camPos.x;
        const float dy = targetPos.y - camPos.y;
        const float dz = targetPos.z - camPos.z;
        const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (std::isfinite(d) && d >= 0.05f) {
            dist = std::clamp(d, kMinDofDist, kMaxDofDist);
        }
    }

    out.focusDist = dist;
    if (!enabled || str <= 0.01f) {
        out.active   = false;
        out.strength = 0.0f;
        return out;
    }

    // Narrower telephoto FOV compresses depth of field; stronger aperture tightens sharp zone
    const float safeFov   = std::isfinite(fovDeg) ? std::clamp(fovDeg, 20.0f, 100.0f) : 52.0f;
    const float fovFactor = std::clamp(safeFov / 55.0f, 0.45f, 1.45f);
    const float sharpHalf = std::max(0.10f, dist * (0.42f - 0.30f * str) * fovFactor);
    const float transBand = std::max(0.25f, dist * (1.25f - 0.72f * str) * fovFactor);

    const float nearIn  = std::max(0.08f, dist - sharpHalf);
    const float nearOut = std::max(0.02f, nearIn - transBand * 0.55f);
    const float farIn   = std::max(nearIn + 0.12f, dist + sharpHalf);
    const float farOut  = std::max(farIn + 0.35f, farIn + transBand * 1.45f);

    out.active         = true;
    out.nearOutOfFocus = nearOut;
    out.nearInFocus    = nearIn;
    out.farInFocus     = farIn;
    out.farOutOfFocus  = farOut;
    out.strength       = str;
    out.shallowMode    = (str >= 0.45f);
    return out;
}

}  // namespace photo_math

#ifndef OSTIM_PHOTO_MATH_ONLY

#include "cinematic_cam.h"
#include "config.h"
#include "natives.h"

class PhotoMode {
public:
    enum class PrevCamKind : int {
        None     = 0,
        FreeCam  = 1,
        Director = 2,
        Pov      = 3
    };

    void applyConfig(const OStimConfig& cfg) {
        dofEnabled_         = cfg.dofEnabled;
        dofAutoFocus_       = cfg.dofAutoFocus;
        dofStrength_        = std::clamp(cfg.dofStrength, 0.0f, 1.0f);
        dofDirectorEnabled_ = cfg.dofDirectorEnabled;
        rollStepDeg_        = std::clamp(cfg.photoModeRollStepDeg, 1.0f, 15.0f);
    }

    void writeToConfig(OStimConfig& cfg) const {
        cfg.dofEnabled           = dofEnabled_;
        cfg.dofAutoFocus         = dofAutoFocus_;
        cfg.dofStrength          = dofStrength_;
        cfg.dofDirectorEnabled   = dofDirectorEnabled_;
        cfg.photoModeRollStepDeg = rollStepDeg_;
    }

    bool isFrozen() const { return frozen_; }
    void setFrozen(bool f) { frozen_ = f; }

    PrevCamKind prevCamKind() const { return prevCamKind_; }
    int prevPovActor() const { return prevPovActor_; }
    void rememberPrevCam(PrevCamKind kind, int povIdx = 0) {
        prevCamKind_  = kind;
        prevPovActor_ = povIdx;
    }

    bool dofEnabled() const { return dofEnabled_; }
    bool dofAutoFocus() const { return dofAutoFocus_; }
    float dofManualDist() const { return dofManualDist_; }
    float dofStrength() const { return dofStrength_; }
    bool dofDirectorEnabled() const { return dofDirectorEnabled_; }
    float lastFocusDist() const { return lastFocusDist_; }
    float rollStepDeg() const { return rollStepDeg_; }
    int focusActorIdx() const { return focusActorIdx_; }

    void setDofEnabled(bool v) { dofEnabled_ = v; }
    void setDofAutoFocus(bool v) { dofAutoFocus_ = v; }
    void setDofManualDist(float d) {
        dofManualDist_ = std::clamp(d, photo_math::kMinDofDist, photo_math::kMaxDofDist);
    }
    void setDofStrength(float s) { dofStrength_ = std::clamp(s, 0.0f, 1.0f); }
    void setDofDirectorEnabled(bool v) { dofDirectorEnabled_ = v; }
    void setFocusActorIdx(int idx) { focusActorIdx_ = idx; }

    photo_math::ManualExprPreset actorExpr(int slot) const {
        if (slot < 0 || slot >= photo_math::kMaxPhotoActors) return photo_math::ManualExprPreset::Auto;
        return actorExpr_[slot];
    }
    void setActorExpr(int slot, photo_math::ManualExprPreset p) {
        if (slot < 0 || slot >= photo_math::kMaxPhotoActors) return;
        actorExpr_[slot] = p;
    }
    void stepActorExpr(int slot, int delta) {
        if (slot < 0 || slot >= photo_math::kMaxPhotoActors) return;
        const int n = static_cast<int>(photo_math::ManualExprPreset::COUNT);
        actorExpr_[slot] = static_cast<photo_math::ManualExprPreset>(
            (static_cast<int>(actorExpr_[slot]) + delta + n) % n);
    }
    void clearAllExprOverrides() {
        for (int i = 0; i < photo_math::kMaxPhotoActors; ++i) {
            actorExpr_[i] = photo_math::ManualExprPreset::Auto;
        }
    }
    bool hasAnyExprOverride() const {
        for (int i = 0; i < photo_math::kMaxPhotoActors; ++i) {
            if (actorExpr_[i] != photo_math::ManualExprPreset::Auto) return true;
        }
        return false;
    }

    void resetOnSceneEnd() {
        frozen_        = false;
        prevCamKind_   = PrevCamKind::None;
        prevPovActor_  = 0;
        focusActorIdx_ = -1;
        clearAllExprOverrides();
    }

    // Applies live DoF + motion-blur suppression to the active script camera handle.
    // Runs strictly on scriptMain fiber.
    void applyToActiveCam(Cam camHandle,
                          bool isFreeOrPhotoCam,
                          bool isDirectorCam,
                          Vector3 camPos,
                          float fovDeg,
                          const cine_math::ShotContext& ctx) {
        if (camHandle == 0 || !nat::doesCamExist(camHandle)) return;

        // Zero camera motion blur during Freeze-Frame so stills are tack-sharp
        if (frozen_) {
            nat::setCamMotionBlurStrength(camHandle, 0.0f);
        }

        const bool wantDof = dofEnabled_ &&
                             (isFreeOrPhotoCam || (isDirectorCam && dofDirectorEnabled_));

        photo_math::Vec3 targetPos{};
        bool hasTarget = false;
        const int focusIdx = resolveFocusActor(ctx, camPos);
        if (focusIdx >= 0 && focusIdx < ctx.actorCount && ctx.actors[focusIdx].valid) {
            const auto& a = ctx.actors[focusIdx];
            targetPos = {a.eyePos.x, a.eyePos.y, a.eyePos.z};
            hasTarget = true;
        } else {
            targetPos = {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.5f};
            hasTarget = true;
        }

        const photo_math::DofComputed dof = photo_math::computeDofParams(
            {camPos.x, camPos.y, camPos.z}, targetPos, hasTarget,
            wantDof, dofAutoFocus_, dofManualDist_, dofStrength_, fovDeg);

        lastFocusDist_ = dof.focusDist;

        if (dof.active) {
            nat::setCamFocusDistanceSafe(camHandle, dof.focusDist);
            nat::setCamDofParamsSafe(camHandle,
                                     dof.nearOutOfFocus, dof.nearInFocus,
                                     dof.farInFocus, dof.farOutOfFocus,
                                     dof.strength, dof.shallowMode);
        } else if (wasDofApplied_) {
            // Cleanly relax DoF back to neutral when user toggles it off
            nat::setCamDofParamsSafe(camHandle, 0.05f, 0.10f, 200.0f, 400.0f, 0.0f, false);
        }
        wasDofApplied_ = dof.active;
    }

private:
    int resolveFocusActor(const cine_math::ShotContext& ctx, Vector3 camPos) const {
        if (focusActorIdx_ >= 0 && focusActorIdx_ < ctx.actorCount && ctx.actors[focusActorIdx_].valid) {
            return focusActorIdx_;
        }
        // Auto focus picks the actor closest to camera (natural portrait autofocus!)
        int bestIdx = -1;
        float bestDistSq = 1e30f;
        for (int i = 0; i < ctx.actorCount; ++i) {
            if (!ctx.actors[i].valid) continue;
            const float dx = ctx.actors[i].eyePos.x - camPos.x;
            const float dy = ctx.actors[i].eyePos.y - camPos.y;
            const float dz = ctx.actors[i].eyePos.z - camPos.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < bestDistSq) {
                bestDistSq = d2;
                bestIdx    = i;
            }
        }
        return bestIdx;
    }

    bool                         frozen_             = false;
    PrevCamKind                  prevCamKind_        = PrevCamKind::None;
    int                          prevPovActor_       = 0;
    bool                         dofEnabled_         = false;
    bool                         dofAutoFocus_       = true;
    float                        dofManualDist_      = 1.60f;
    float                        dofStrength_        = 0.65f;
    bool                         dofDirectorEnabled_ = false;
    float                        lastFocusDist_      = 1.60f;
    float                        rollStepDeg_        = 3.0f;
    int                          focusActorIdx_      = -1;  // -1 = Auto nearest
    bool                         wasDofApplied_      = false;
    photo_math::ManualExprPreset actorExpr_[photo_math::kMaxPhotoActors]{};
};

#endif  // OSTIM_PHOTO_MATH_ONLY

}  // namespace ostim
