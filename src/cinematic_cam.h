// src/cinematic_cam.h — Cinematic Camera Director + First-Person POV for OStimGTA (GTA VI 1.0.2.1 / ViceHook).
// Inspired by Skyrim OStim's Cinematic Camera & Improved Camera POV ecosystems.
//
// Architecture:
//   - ostim::cine_math: pure deterministic 3D cinematography & POV math (header-only, zero Win32/RAGE deps).
//   - ostim::CinematicCam: Fiber 1 (scriptMain) runtime controller using verified RAGE camera & LOS raycast natives.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#if (defined(_WIN32) || defined(OSTIM_PENGVIN)) && !defined(OSTIM_CINE_MATH_ONLY)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "config.h"
#include "hook_stub.h"
#include "natives.h"
#endif

namespace ostim {

enum class CineMode : uint8_t {
    Off            = 0,
    Director       = 1,
    FirstPersonPOV = 2,
};

enum class CineShotType : uint8_t {
    EstablishingOrbit = 0,  // Wide graceful orbit framing both actors
    FaceCloseUp       = 1,  // Intimate front-3/4 close-up on primary/climaxing actor's face
    PartnerReaction   = 2,  // Front-3/4 close-up on partner's facial reaction
    ActionDetail      = 3,  // Medium-tight angle centered on torso/hip interaction zone
    LowHeroAngle      = 4,  // Dramatic slightly low angle gliding around the scene
    TopDownIntimate   = 5,  // Elevated intimate angle looking gently down at faces & upper bodies
    COUNT
};

namespace cine_math {

static constexpr float kPi      = 3.14159265358979323846f;
static constexpr float kDeg2Rad = kPi / 180.0f;
static constexpr float kRad2Deg = 180.0f / kPi;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(const Vec3& a, float s)       { return {a.x * s, a.y * s, a.z * s}; }

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3  cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
inline Vec3  normalize(const Vec3& v, const Vec3& fallback = {0.0f, 1.0f, 0.0f}) {
    const float l = length(v);
    if (l < 1e-5f || !std::isfinite(l)) return fallback;
    const float inv = 1.0f / l;
    return {v.x * inv, v.y * inv, v.z * inv};
}
inline Vec3 lerp(const Vec3& a, const Vec3& b, float t) {
    const float u = std::clamp(t, 0.0f, 1.0f);
    return {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, a.z + (b.z - a.z) * u};
}

inline float wrapPi(float rad) {
    while (rad >  kPi) rad -= 2.0f * kPi;
    while (rad < -kPi) rad += 2.0f * kPi;
    return rad;
}

inline float wrap180(float deg) {
    while (deg >  180.0f) deg -= 360.0f;
    while (deg < -180.0f) deg += 360.0f;
    return deg;
}

inline float expAlpha(float dtSec, float rateHz) {
    return 1.0f - std::exp(-std::max(0.0f, dtSec) * std::max(0.01f, rateHz));
}

inline float lerpAngle(float curRad, float tgtRad, float alpha) {
    return wrapPi(curRad + wrapPi(tgtRad - curRad) * std::clamp(alpha, 0.0f, 1.0f));
}

// Convert a unit look direction vector in RAGE world space (+Y North/forward, +X East/right, +Z Up)
// into FreeCam/RAGE Euler pitch & yaw (radians, rotation order 2):
//   dir = {-sin(yaw)*cos(pitch), cos(yaw)*cos(pitch), sin(pitch)}
inline void dirToPitchYaw(const Vec3& dirIn, float& outPitchRad, float& outYawRad) {
    const Vec3 d = normalize(dirIn, {0.0f, 1.0f, 0.0f});
    outPitchRad  = std::asin(std::clamp(d.z, -0.998f, 0.998f));
    outYawRad    = std::atan2(-d.x, d.y);
}

inline Vec3 pitchYawToDir(float pitchRad, float yawRad) {
    const float cp = std::cos(pitchRad);
    const float sp = std::sin(pitchRad);
    const float cy = std::cos(yawRad);
    const float sy = std::sin(yawRad);
    return {-sy * cp, cy * cp, sp};
}

struct ActorPoseBrief {
    bool valid   = false;
    bool isFemale = true;
    bool isClimaxing = false;
    bool isAfterglow = false;
    Vec3 eyePos{};
    Vec3 faceFwd{0.0f, 1.0f, 0.0f};
    Vec3 faceUp{0.0f, 0.0f, 1.0f};
    Vec3 neckPos{};
    bool hasNeck = false;
    Vec3 torsoFwd{0.0f, 1.0f, 0.0f};
    Vec3 torsoUp{0.0f, 0.0f, 1.0f};
    bool hasTorso = false;
    Vec3 hipPos{};
};

struct ShotContext {
    Vec3  sceneCenter{};
    float sceneHeadingRad = 0.0f;
    int   actorCount      = 0;
    ActorPoseBrief actors[8]{};
    bool  isOral          = false;
    bool  isKiss          = false;
    bool  anyClimax       = false;
    int   climaxActorIdx  = -1;
    bool  anyAfterglow    = false;
    float climaxProgress01 = 0.0f;  // 0..1 when anyClimax
    float normSpeed01     = 0.3f;   // 0..1
};

struct ShotSpec {
    CineShotType type       = CineShotType::EstablishingOrbit;
    int          focusActor = 0;      // actor index for face/reaction shots
    float        sideSign   = 1.0f;   // +1 or -1 for front-3/4 offset side
    float        orbitSpeed = 0.07f;  // rad/s slow dolly/orbit drift
    float        baseFov    = 46.0f;  // degrees
    float        baseDist   = 1.80f;  // meters
    float        elevRad    = 0.14f;  // elevation angle
    float        azimOffRad = 0.0f;   // azimuth offset
    float        durationSec = 9.0f;
    bool         isOrgasmCut = false;
    Vec3         anchorFwd{0.0f, 1.0f, 0.0f};  // shot-start faceFwd anchor (prevents camera whipping with head bob)
    bool         hasAnchorFwd = false;
};

struct CameraPose {
    Vec3  pos{};
    Vec3  focusPos{};
    float pitchRad = 0.0f;
    float rollRad  = 0.0f;
    float yawRad   = 0.0f;
    float fovDeg   = 46.0f;
    // Gimbal-free orthonormal 3D basis (+X right, +Y forward, +Z up) used by First-Person POV
    bool  hasBasis = false;
    Vec3  camRight{1.0f, 0.0f, 0.0f};
    Vec3  camFwd{0.0f, 1.0f, 0.0f};
    Vec3  camUp{0.0f, 0.0f, 1.0f};
    // Optional glance snap-back (in head-relative frame) when torso/neck clamp engaged
    bool  glanceClamped    = false;
    float clampedGlanceYaw = 0.0f;
    float clampedGlancePit = 0.0f;
};

// Short human-readable shot tag for HUD display
inline const char* shotShortName(CineShotType t) {
    switch (t) {
        case CineShotType::EstablishingOrbit: return "ORBIT";
        case CineShotType::FaceCloseUp:       return "FACE";
        case CineShotType::PartnerReaction:   return "REACT";
        case CineShotType::ActionDetail:      return "DETAIL";
        case CineShotType::LowHeroAngle:      return "LOW";
        case CineShotType::TopDownIntimate:   return "HIGH";
        default:                              return "CINE";
    }
}

// Pick next shot archetype weighted by scene context (avoiding immediate repeats).
// `rng01` is a uniform random float in [0, 1).
inline ShotSpec chooseNextShot(const ShotContext& ctx,
                               CineShotType prevShot,
                               int prevFocusActor,
                               float cutIntervalSec,
                               float rng01,
                               float sideRng01,
                               bool forceOrgasmCut) {
    ShotSpec s{};
    s.sideSign = (sideRng01 >= 0.5f) ? 1.0f : -1.0f;
    const float baseDur = std::clamp(cutIntervalSec, 3.0f, 30.0f);

    auto lockFaceAnchor = [&](ShotSpec& sp) {
        if (sp.type != CineShotType::FaceCloseUp && sp.type != CineShotType::PartnerReaction) return;
        const int fi = std::clamp(sp.focusActor, 0, std::max(0, ctx.actorCount - 1));
        if (fi < 0 || fi >= ctx.actorCount || !ctx.actors[fi].valid) return;
        Vec3 fh = {ctx.actors[fi].faceFwd.x, ctx.actors[fi].faceFwd.y, ctx.actors[fi].faceFwd.z * 0.35f};
        if (length(fh) < 0.20f) {
            fh = {ctx.actors[fi].faceUp.x, ctx.actors[fi].faceUp.y, 0.0f};
            if (length(fh) < 0.20f) {
                fh = {-std::sin(ctx.sceneHeadingRad), std::cos(ctx.sceneHeadingRad), 0.0f};
            }
        }
        sp.anchorFwd    = normalize(fh);
        sp.hasAnchorFwd = true;
    };

    // Priority 1: Orgasm Hero Close-Up Cut on climaxing actor
    if (forceOrgasmCut && ctx.anyClimax && ctx.climaxActorIdx >= 0 && ctx.climaxActorIdx < ctx.actorCount) {
        s.type        = CineShotType::FaceCloseUp;
        s.focusActor  = ctx.climaxActorIdx;
        s.orbitSpeed  = 0.035f * s.sideSign;
        s.baseFov     = 38.0f;  // smoothly zooms in toward 32 deg through climax peak
        s.baseDist    = 0.68f;
        s.elevRad     = 0.06f;
        s.azimOffRad  = 0.34f * s.sideSign;  // flattering front-3/4 angle
        s.durationSec = std::max(5.5f, baseDur * 0.85f);
        s.isOrgasmCut = true;
        lockFaceAnchor(s);
        return s;
    }

    // Build context-aware shot weights
    float w[static_cast<int>(CineShotType::COUNT)] = {
        1.20f,  // EstablishingOrbit
        1.35f,  // FaceCloseUp
        1.10f,  // PartnerReaction
        1.25f,  // ActionDetail
        0.75f,  // LowHeroAngle
        0.70f,  // TopDownIntimate
    };

    if (ctx.actorCount < 2) {
        w[static_cast<int>(CineShotType::PartnerReaction)] = 0.0f;
    }
    if (ctx.isKiss || ctx.anyAfterglow) {
        w[static_cast<int>(CineShotType::FaceCloseUp)]     *= 1.65f;
        w[static_cast<int>(CineShotType::PartnerReaction)] *= 1.40f;
        w[static_cast<int>(CineShotType::TopDownIntimate)] *= 1.25f;
        w[static_cast<int>(CineShotType::ActionDetail)]    *= 0.55f;
    } else if (ctx.isOral) {
        w[static_cast<int>(CineShotType::FaceCloseUp)]     *= 1.50f;
        w[static_cast<int>(CineShotType::ActionDetail)]    *= 1.35f;
        w[static_cast<int>(CineShotType::LowHeroAngle)]    *= 1.20f;
    } else if (ctx.normSpeed01 > 0.65f) {
        w[static_cast<int>(CineShotType::ActionDetail)]    *= 1.30f;
        w[static_cast<int>(CineShotType::LowHeroAngle)]    *= 1.25f;
    }

    // Prevent immediate repeat of identical archetype
    if (prevShot < CineShotType::COUNT) {
        w[static_cast<int>(prevShot)] *= 0.08f;
    }

    float sum = 0.0f;
    for (float wi : w) sum += wi;
    float pick = std::clamp(rng01, 0.0f, 0.9999f) * ((sum > 1e-4f) ? sum : 1.0f);
    CineShotType chosen = CineShotType::EstablishingOrbit;
    for (int i = 0; i < static_cast<int>(CineShotType::COUNT); ++i) {
        pick -= w[i];
        if (pick <= 0.0f) {
            chosen = static_cast<CineShotType>(i);
            break;
        }
    }

    s.type = chosen;
    // Choose focus actor: prefer female actor for FaceCloseUp unless alternating
    int primaryIdx = 0;
    for (int i = 0; i < ctx.actorCount && i < 8; ++i) {
        if (ctx.actors[i].valid && ctx.actors[i].isFemale) {
            primaryIdx = i;
            break;
        }
    }
    int partnerIdx = (ctx.actorCount >= 2) ? ((primaryIdx + 1) % ctx.actorCount) : 0;

    switch (chosen) {
        case CineShotType::EstablishingOrbit:
            s.focusActor  = primaryIdx;
            s.orbitSpeed  = 0.095f * s.sideSign;
            s.baseFov     = 50.0f;
            s.baseDist    = 2.15f;
            s.elevRad     = 0.16f;
            s.azimOffRad  = 0.65f * s.sideSign;
            s.durationSec = baseDur * 1.05f;
            break;
        case CineShotType::FaceCloseUp:
            s.focusActor  = (prevShot == CineShotType::FaceCloseUp && ctx.actorCount >= 2)
                                ? ((prevFocusActor + 1) % ctx.actorCount)
                                : primaryIdx;
            s.orbitSpeed  = 0.045f * s.sideSign;
            s.baseFov     = 37.0f;
            s.baseDist    = 0.78f;
            s.elevRad     = 0.05f;
            s.azimOffRad  = 0.36f * s.sideSign;  // Front-3/4 angle
            s.durationSec = baseDur * 0.90f;
            break;
        case CineShotType::PartnerReaction:
            s.focusActor  = partnerIdx;
            s.orbitSpeed  = 0.048f * s.sideSign;
            s.baseFov     = 39.0f;
            s.baseDist    = 0.86f;
            s.elevRad     = 0.07f;
            s.azimOffRad  = 0.40f * s.sideSign;
            s.durationSec = baseDur * 0.85f;
            break;
        case CineShotType::ActionDetail:
            s.focusActor  = primaryIdx;
            s.orbitSpeed  = 0.070f * s.sideSign;
            s.baseFov     = 43.0f;
            s.baseDist    = 1.28f;
            s.elevRad     = 0.12f;
            s.azimOffRad  = 1.15f * s.sideSign;  // Side/three-quarter profile
            s.durationSec = baseDur;
            break;
        case CineShotType::LowHeroAngle:
            s.focusActor  = primaryIdx;
            s.orbitSpeed  = 0.085f * s.sideSign;
            s.baseFov     = 46.0f;
            s.baseDist    = 1.65f;
            s.elevRad     = -0.09f;  // Subtle upward hero tilt
            s.azimOffRad  = 0.85f * s.sideSign;
            s.durationSec = baseDur * 0.95f;
            break;
        case CineShotType::TopDownIntimate:
        default:
            s.focusActor  = primaryIdx;
            s.orbitSpeed  = 0.060f * s.sideSign;
            s.baseFov     = 48.0f;
            s.baseDist    = 1.72f;
            s.elevRad     = 0.56f;   // ~32 deg elevated intimate overview
            s.azimOffRad  = 0.45f * s.sideSign;
            s.durationSec = baseDur;
            break;
    }
    lockFaceAnchor(s);
    return s;
}

// Compute the ideal camera pose for a given ShotSpec at `shotElapsedSec`.
// FaceCloseUp & PartnerReaction anchor to the actor's face forward vector so close-ups
// ALWAYS frame the front/3-quarter of the face rather than the back of the head!
inline CameraPose evaluateShotPose(const ShotContext& ctx,
                                   const ShotSpec& spec,
                                   float shotElapsedSec,
                                   float distMult,
                                   float fovOffsetDeg,
                                   float handheldStrength,
                                   float totalTimeSec) {
    CameraPose out{};
    const float dMult = std::clamp(distMult, 0.55f, 2.20f);
    const int fIdx = std::clamp(spec.focusActor, 0, std::max(0, ctx.actorCount - 1));
    const bool hasFocusActor = (fIdx >= 0 && fIdx < ctx.actorCount && ctx.actors[fIdx].valid);

    // Compute scene midpoint across valid actors (fallback to sceneCenter + 0.85m)
    Vec3 midHip = {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.82f};
    Vec3 midFace = {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 1.20f};
    if (ctx.actorCount > 0) {
        Vec3 hSum{}, eSum{};
        int cnt = 0;
        for (int i = 0; i < ctx.actorCount && i < 8; ++i) {
            if (!ctx.actors[i].valid) continue;
            hSum = hSum + ctx.actors[i].hipPos;
            eSum = eSum + ctx.actors[i].eyePos;
            ++cnt;
        }
        if (cnt > 0) {
            const float inv = 1.0f / static_cast<float>(cnt);
            midHip  = hSum * inv;
            midFace = eSum * inv;
        }
    }

    float fov = spec.baseFov + fovOffsetDeg;
    float dist = spec.baseDist * dMult;
    Vec3 focus = midHip;
    Vec3 camPos{};

    if ((spec.type == CineShotType::FaceCloseUp || spec.type == CineShotType::PartnerReaction) && hasFocusActor) {
        const ActorPoseBrief& act = ctx.actors[fIdx];
        focus = act.eyePos;
        // Use shot-start face forward anchor so the camera orbits smoothly instead of whipping
        // left-right on a 0.8m lever arm with every head nod/thrust!
        Vec3 fwdH = spec.hasAnchorFwd
                        ? spec.anchorFwd
                        : Vec3{act.faceFwd.x, act.faceFwd.y, act.faceFwd.z * 0.35f};
        if (length(fwdH) < 0.15f) {
            fwdH = {-std::sin(ctx.sceneHeadingRad), std::cos(ctx.sceneHeadingRad), 0.0f};
        }
        fwdH = normalize(fwdH);
        const Vec3 worldUp = {0.0f, 0.0f, 1.0f};
        Vec3 right = normalize(cross(fwdH, worldUp), {1.0f, 0.0f, 0.0f});

        // Slow graceful arc across the front-3/4 hemisphere (never drifting behind the head!)
        const float driftAz = std::clamp(spec.azimOffRad + spec.orbitSpeed * shotElapsedSec, -0.78f, 0.78f);
        const float elev    = std::clamp(spec.elevRad, -0.25f, 0.45f);

        // During an Orgasm Hero Cut, smoothly push in + tighten FOV toward climax peak
        if (spec.isOrgasmCut) {
            const float prog = std::clamp(ctx.climaxProgress01, 0.0f, 1.0f);
            const float push = std::sin(prog * kPi);  // peaks cleanly mid-orgasm then eases slightly
            dist *= (1.0f - 0.16f * push);
            fov  -= 5.5f * push;
        }

        const float ce = std::cos(elev);
        const float se = std::sin(elev);
        const Vec3 dirFromFace = normalize(fwdH * (std::cos(driftAz) * ce) +
                                           right * (std::sin(driftAz) * ce) +
                                           worldUp * se);
        camPos = focus + dirFromFace * std::clamp(dist, 0.42f, 2.5f);
    } else {
        // Scene-centered shots (Orbit, Detail, LowHero, TopDown)
        if (spec.type == CineShotType::ActionDetail) {
            focus = lerp(midHip, midFace, 0.28f);
        } else if (spec.type == CineShotType::TopDownIntimate) {
            focus = lerp(midHip, midFace, 0.55f);
        } else {
            focus = lerp(midHip, midFace, 0.42f);
        }

        const float azim = wrapPi(ctx.sceneHeadingRad + spec.azimOffRad + spec.orbitSpeed * shotElapsedSec);
        const float elev = std::clamp(spec.elevRad, -0.22f, 0.92f);
        const float ce   = std::cos(elev);
        const float se   = std::sin(elev);

        // Subtle dolly breathing over the duration of the shot
        const float dolly = 1.0f - 0.05f * std::sin(std::clamp(shotElapsedSec / std::max(1.0f, spec.durationSec), 0.0f, 1.0f) * kPi);
        const float r     = std::clamp(dist * dolly, 0.65f, 6.0f);

        camPos.x = focus.x - std::sin(azim) * ce * r;
        camPos.y = focus.y + std::cos(azim) * ce * r;
        camPos.z = focus.z + se * r;
    }

    // Clamp camera Z above scene floor so low hero angles never clip under the floor
    const float minFloorZ = ctx.sceneCenter.z + 0.18f;
    if (camPos.z < minFloorZ) camPos.z = minFloorZ;

    // Organic dual-frequency handheld breathing / micro-sway
    const float hh = std::clamp(handheldStrength, 0.0f, 1.5f);
    float swayPitch = 0.0f;
    float swayYaw   = 0.0f;
    float swayRoll  = 0.0f;
    if (hh > 0.001f) {
        const float climaxBoost = spec.isOrgasmCut ? 1.45f : 1.0f;
        const float s = hh * climaxBoost;
        swayPitch = (std::sin(totalTimeSec * 1.45f) * 0.0042f + std::sin(totalTimeSec * 2.71f + 1.1f) * 0.0021f) * s;
        swayYaw   = (std::cos(totalTimeSec * 1.13f + 0.6f) * 0.0052f + std::sin(totalTimeSec * 2.19f) * 0.0024f) * s;
        swayRoll  = (std::sin(totalTimeSec * 0.87f + 2.0f) * 0.0085f) * s;
        camPos.z += std::sin(totalTimeSec * 1.38f) * 0.008f * s;
    }

    float pitch = 0.0f, yaw = 0.0f;
    dirToPitchYaw(focus - camPos, pitch, yaw);

    out.pos      = camPos;
    out.focusPos = focus;
    out.pitchRad = std::clamp(pitch + swayPitch, -1.35f, 1.35f);
    out.yawRad   = wrapPi(yaw + swayYaw);
    out.rollRad  = std::clamp(swayRoll, -0.06f, 0.06f);
    out.fovDeg   = std::clamp(fov, 24.0f, 82.0f);
    return out;
}

// Wall / occlusion pullback: given a LOS ray hit between focusPos and desiredPos,
// pull the camera cleanly in front of the wall with safe clearance.
inline Vec3 applyWallPullback(const Vec3& focusPos, const Vec3& desiredPos, bool hit, const Vec3& hitPos) {
    if (!hit) return desiredPos;
    const Vec3 delta = hitPos - focusPos;
    const float hitDist = length(delta);
    if (hitDist < 0.05f || !std::isfinite(hitDist)) return desiredPos;
    const float desiredDist = length(desiredPos - focusPos);
    if (hitDist >= desiredDist) return desiredPos;

    // Pull 14cm forward from the hit surface while preserving at least 0.30m from actor focus
    const float safeDist = std::max(0.30f, hitDist - 0.14f);
    const Vec3 dir = normalize(delta);
    return focusPos + dir * std::min(safeDist, desiredDist);
}

// First-Person POV camera pose attached to an actor's head/eye bridge.
// Pushes eye anchor slightly forward (+0.11m along faceFwd) so hair/eyelids never clip the near plane,
// and layers bounded mouse-look glance offsets on top of the actor's live head orientation.
inline CameraPose evaluateFirstPersonPOV(const ActorPoseBrief& actor,
                                         float glanceYawRad,
                                         float glancePitchRad,
                                         float fovDeg,
                                         float handheldStrength,
                                         float totalTimeSec,
                                         const ShotContext* ctx = nullptr,
                                         int povActorIdx = -1,
                                         float aspect = 0.0f) {
    CameraPose out{};
    const Vec3 worldUp{0.0f, 0.0f, 1.0f};
    const Vec3 fwd = normalize(actor.faceFwd, {0.0f, 1.0f, 0.0f});
    const Vec3 up  = normalize(actor.faceUp,  worldUp);

    // Orthonormal head frame (gimbal-free at any pitch, including lying flat looking straight up/down)
    Vec3 headRight = cross(fwd, up);
    if (length(headRight) < 1e-4f) {
        headRight = cross(fwd, (std::abs(fwd.z) < 0.9f) ? worldUp : Vec3{1.0f, 0.0f, 0.0f});
    }
    headRight = normalize(headRight, {1.0f, 0.0f, 0.0f});
    const Vec3 headUp = normalize(cross(headRight, fwd), up);

    const float gYaw   = actor.hasTorso ? wrapPi(glanceYawRad)
                                        : std::clamp(glanceYawRad, -1.65f, 1.65f);
    const float gPitch = std::clamp(glancePitchRad, -2.10f, 1.80f);

    // True eye-level placement (0 cm offset): the POV actor's own SKEL_Neck1 is collapsed post-pose
    // in SkeletonEngine (paired with GPU strand-hair cull and 0.02m near clip).
    // If a partner's head (kissing) or pelvis (facesitting) penetrates the lens clearance sphere,
    // smoothly pull the camera backward along a neck-safe pullDir (kept in the head's sagittal plane
    // so partner approach never shifts the camera left-right).
    Vec3 pullDir = fwd * (-1.0f);
    if (actor.hasNeck) {
        const Vec3 vNeckEye = actor.neckPos - actor.eyePos;
        if (length(vNeckEye) > 0.01f) {
            const Vec3 toNeck = normalize(vNeckEye);
            const float intoNeck = dot(pullDir, toNeck);
            if (intoNeck > 0.0f) {
                // Never pull backward into our own neck/chest when the head is tilted back or turned
                pullDir = pullDir - toNeck * intoNeck;
            }
        }
    }
    // Keep pullback strictly in the head's sagittal plane (no lateral sway when partner approaches)
    pullDir = normalize(pullDir - headRight * dot(pullDir, headRight), fwd * (-1.0f));

    float pullBack = 0.0f;
    if (ctx && ctx->actorCount >= 2) {
        auto checkSphere = [&](const Vec3& center, float radius) {
            const Vec3 d = actor.eyePos - center;
            const float d2 = dot(d, d);
            const float r2 = radius * radius;
            if (d2 >= r2) return;
            const float b = -dot(d, pullDir);
            const float disc = b * b - (d2 - r2);
            if (disc <= 0.0f) return;
            const float t = b + std::sqrt(disc);
            if (t > pullBack) pullBack = t;
        };
        for (int j = 0; j < ctx->actorCount && j < 8; ++j) {
            if (j == povActorIdx || !ctx->actors[j].valid) continue;
            checkSphere(ctx->actors[j].eyePos, 0.165f);  // kissing / face-to-face clearance
            checkSphere(ctx->actors[j].hipPos, 0.220f);  // facesitting / pelvis-on-face clearance
        }
        pullBack = std::clamp(pullBack, 0.0f, 0.22f);
    }
    out.pos = actor.eyePos + pullDir * pullBack;
    if (actor.hasNeck) {
        const Vec3 fromNeck = out.pos - actor.neckPos;
        const float dNeck = length(fromNeck);
        if (dNeck > 1e-4f && dNeck < 0.105f) {
            out.pos = actor.neckPos + fromNeck * (0.105f / dNeck);
        }
    }
    if (ctx && pullBack > 0.001f) {
        const float minFloorZ = ctx->sceneCenter.z + 0.04f;
        if (out.pos.z < minFloorZ) out.pos.z = minFloorZ;
    }
    out.focusPos = out.pos + fwd * 0.80f;

    const float hh = std::clamp(handheldStrength, 0.0f, 1.5f);
    const float breathPitch = std::sin(totalTimeSec * 1.65f) * 0.0045f * hh;

    // Base camera up: 72% horizon-stabilized (worldUp) + 28% headUp when upright, smoothly fading to
    // 100% headUp as gaze approaches vertical (supine/prone missionary) or inverted.
    // Eliminates zenith gimbal-lock yaw/roll oscillation when lying on the back looking up.
    const Vec3 wUpPerp = worldUp - fwd * dot(worldUp, fwd);
    const float wUpLen = length(wUpPerp);
    const float vertT  = std::clamp((std::abs(fwd.z) - 0.50f) / 0.35f, 0.0f, 1.0f);
    const float vert01 = vertT * vertT * (3.0f - 2.0f * vertT);  // 0 below 30 deg, 1 above 58 deg
    const float upright01 = std::clamp((dot(headUp, worldUp) + 0.25f) / 0.55f, 0.0f, 1.0f);
    const float horizonW  = 0.72f * (1.0f - vert01) * upright01;
    Vec3 baseUp = headUp;
    if (wUpLen > 0.05f && horizonW > 1e-3f) {
        const Vec3 wUpUnit = wUpPerp * (1.0f / wUpLen);
        baseUp = normalize(wUpUnit * horizonW + headUp * (1.0f - horizonW), headUp);
    }
    const Vec3 baseRight = normalize(cross(fwd, baseUp), headRight);
    baseUp = normalize(cross(baseRight, fwd), headUp);

    const float clampedFov = std::clamp(fovDeg, 52.0f, 92.0f);
    const float effGPitch  = actor.hasTorso || actor.hasNeck
                                 ? gPitch
                                 : std::clamp(gPitch, -1.28f + 0.22f * std::clamp(pullBack / 0.22f, 0.0f, 1.0f), 1.35f);
    const float pOff = std::clamp(effGPitch + breathPitch, -1.48f, 1.45f);

    // Apply mouse-look glance (gYaw around baseUp, pOff around yawed right) directly in 3D
    const float gcy = std::cos(gYaw), gsy = std::sin(gYaw);
    const float gcp = std::cos(pOff), gsp = std::sin(pOff);
    const Vec3 dir1   = fwd * gcy - baseRight * gsy;
    Vec3 lookRight    = normalize(baseRight * gcy + fwd * gsy, baseRight);
    Vec3 lookDir      = normalize(dir1 * gcp + baseUp * gsp, fwd);
    Vec3 lookUp       = normalize(cross(lookRight, lookDir), baseUp);

    bool clamped = false;
    if (actor.hasTorso || actor.hasNeck) {
        // 1. Torso-relative anatomical yaw clamp (±93 deg around chest forward in torso's 3D basis):
        //    even if the animation turns the head 80 deg left, looking right still reaches -93 deg
        //    relative to the body, and looking left stops at +93 deg instead of twisting 175 deg behind the back!
        if (actor.hasTorso) {
            const Vec3 tUp    = normalize(actor.torsoUp, worldUp);
            const Vec3 tFwd   = normalize(actor.torsoFwd - tUp * dot(actor.torsoFwd, tUp), {0.0f, 1.0f, 0.0f});
            const Vec3 tRight = normalize(cross(tFwd, tUp), {1.0f, 0.0f, 0.0f});
            float lx = dot(lookDir, tRight);
            float ly = dot(lookDir, tFwd);
            float lz = dot(lookDir, tUp);
            const float hLen = std::sqrt(lx * lx + ly * ly);
            if (hLen > 1e-4f) {
                const float bodyYaw = std::atan2(-lx, ly);  // 0=chest fwd, +left, -right
                constexpr float kMaxTorsoYaw = 1.62f;       // ±93 deg relative to chest
                if (std::abs(bodyYaw) > kMaxTorsoYaw) {
                    const float cYaw = std::clamp(bodyYaw, -kMaxTorsoYaw, kMaxTorsoYaw);
                    lx = -std::sin(cYaw) * hLen;
                    ly =  std::cos(cYaw) * hLen;
                    lookDir = normalize(tRight * lx + tFwd * ly + tUp * lz, tFwd);
                    clamped = true;
                }
            }
        }

        if (clamped) {
            lookRight = normalize(cross(lookDir, lookUp), lookRight);
            lookUp    = normalize(cross(lookRight, lookDir), lookUp);
        }

        // 2. Aspect-aware 3D rectangular-frustum neck-avoidance cone relative to eyePos & live head/torso
        //    rotation (anchored to eyePos rather than pulled-back out.pos so partner-proximity pullBack
        //    never brings neckPos in front of the lens and deflects lookDir sideways!).
        if (actor.hasNeck) {
            const Vec3 vNeck = actor.neckPos - actor.eyePos;
            const float dNeck = length(vNeck);
            if (dNeck > 0.01f) {
                float effAspect = aspect;
                if (effAspect < 1.0f || effAspect > 4.0f) {
                    const int sx = GetSystemMetrics(SM_CXSCREEN);
                    const int sy = GetSystemMetrics(SM_CYSCREEN);
                    effAspect = (sx > 0 && sy > 0)
                                    ? std::clamp(static_cast<float>(sx) / static_cast<float>(sy), 1.0f, 4.0f)
                                    : (16.0f / 9.0f);
                }
                const Vec3 dirToNeck = vNeck * (1.0f / dNeck);
                // Use gimbal-free lookRight/lookUp directly (no cross(lookDir, worldUp) singularity!)
                const float nx = dot(dirToNeck, lookRight);
                const float ny = dot(dirToNeck, lookUp);
                const float tanY = std::tan(0.5f * clampedFov * kDeg2Rad);
                const float tanX = tanY * effAspect;
                const float edgeScale = std::max(std::abs(nx) / tanX, std::abs(ny) / tanY);
                const float halfFovAlongDir = (edgeScale > 1e-4f)
                                                  ? std::atan(std::sqrt(nx * nx + ny * ny) / edgeScale)
                                                  : (0.5f * clampedFov * kDeg2Rad);

                const float neckAng  = std::asin(std::clamp(0.058f / std::max(dNeck, 0.06f), 0.0f, 0.92f));
                const float minClear = std::clamp(0.92f * halfFovAlongDir + neckAng, 0.58f, 1.48f);
                const float cosA     = dot(lookDir, dirToNeck);
                const float cosMin   = std::cos(minClear);
                if (cosA > cosMin) {
                    Vec3 perp = lookDir - dirToNeck * cosA;
                    if (length(perp) < 1e-4f) {
                        perp = fwd - dirToNeck * dot(fwd, dirToNeck);
                        if (length(perp) < 1e-4f) perp = headUp - dirToNeck * dot(headUp, dirToNeck);
                    }
                    perp = normalize(perp, {0.0f, 1.0f, 0.0f});
                    lookDir = normalize(dirToNeck * cosMin + perp * std::sin(minClear), fwd);
                    lookRight = normalize(cross(lookDir, lookUp), lookRight);
                    lookUp    = normalize(cross(lookRight, lookDir), lookUp);
                    clamped   = true;
                }
            }
        }
    }

    if (clamped) {
        const float dFwd   = dot(lookDir, fwd);
        const float dRight = dot(lookDir, baseRight);
        const float dUp    = dot(lookDir, baseUp);
        out.glanceClamped    = true;
        out.clampedGlancePit = std::clamp(std::asin(std::clamp(dUp, -0.999f, 0.999f)) - breathPitch, -2.10f, 1.80f);
        out.clampedGlanceYaw = (dFwd * dFwd + dRight * dRight > 1e-6f) ? std::atan2(-dRight, dFwd) : gYaw;
    }

    // Store gimbal-free 3D basis for per-frame camera hook
    out.hasBasis = true;
    out.camRight = lookRight;
    out.camFwd   = lookDir;
    out.camUp    = lookUp;

    // Also populate Euler angles for fallback native setCamRot path
    float wantPitch = 0.0f, wantYaw = 0.0f;
    dirToPitchYaw(lookDir, wantPitch, wantYaw);
    const float ecy = std::cos(wantYaw), esy = std::sin(wantYaw);
    const float ecp = std::cos(wantPitch), esp = std::sin(wantPitch);
    const Vec3 r0{ecy, esy, 0.0f};
    const Vec3 u0{esy * esp, -ecy * esp, ecp};
    out.pitchRad = std::clamp(wantPitch, -1.55f, 1.55f);
    out.yawRad   = wrapPi(wantYaw);
    out.rollRad  = std::atan2(dot(lookUp, r0), dot(lookUp, u0));
    out.fovDeg   = clampedFov;
    return out;
}

}  // namespace cine_math

#if (defined(_WIN32) || defined(OSTIM_PENGVIN)) && !defined(OSTIM_CINE_MATH_ONLY)

// ============================================================================
//  CinematicCam — Fiber 1 (scriptMain) Runtime Director + First-Person POV
// ============================================================================
class CinematicCam {
public:
    static constexpr float kPi      = cine_math::kPi;
    static constexpr float kDeg2Rad = cine_math::kDeg2Rad;
    static constexpr float kRad2Deg = cine_math::kRad2Deg;

    bool isActive() const { return mode_ != CineMode::Off; }
    CineMode mode() const { return mode_; }
    int povActorIdx() const { return povActorIdx_; }
    const char* currentShotLabel() const {
        if (mode_ == CineMode::FirstPersonPOV) return "POV";
        if (mode_ == CineMode::Director) {
            return currentShot_.isOrgasmCut ? "CLIMAX" : cine_math::shotShortName(currentShot_.type);
        }
        return "";
    }

    void applyConfig(const OStimConfig& cfg) {
        cutIntervalSec_   = std::clamp(cfg.cinematicCutIntervalSec, 3.0f, 30.0f);
        climaxFocus_      = cfg.cinematicClimaxFocus;
        handheldStrength_ = std::clamp(cfg.cinematicHandheld, 0.0f, 1.5f);
        wallAvoid_        = cfg.cinematicWallAvoid;
    }

    bool startDirector(const cine_math::ShotContext& ctx, bool rotIsDegrees) {
        rotIsDegrees_ = rotIsDegrees;
        const bool wasActive = (mode_ != CineMode::Off && cam_ >= 0 && nat::doesCamExist(cam_));
        mode_         = CineMode::Director;
        povActorIdx_  = 0;
        fovOffsetDeg_ = 0.0f;
        distMult_     = 1.0f;
        wasAnyClimax_ = ctx.anyClimax;
        totalTimeSec_ = 0.0f;
        pickNewShot(ctx, ctx.anyClimax && climaxFocus_, true);

        if (!wasActive) {
            if (!createScriptCam()) {
                stop();
                return false;
            }
        } else {
            applyCamTransform();
        }
        return true;
    }

    bool startPOV(int actorIdx, const cine_math::ShotContext& ctx, bool rotIsDegrees) {
        if (ctx.actorCount <= 0) return false;
        rotIsDegrees_   = rotIsDegrees;
        const bool wasActive = (mode_ != CineMode::Off && cam_ >= 0 && nat::doesCamExist(cam_));
        mode_           = CineMode::FirstPersonPOV;
        povActorIdx_    = std::clamp(actorIdx, 0, ctx.actorCount - 1);
        glanceYawRad_   = 0.0f;
        glancePitchRad_ = 0.0f;
        povFovDeg_      = 68.0f;
        haveGpRot_      = false;
        haveCursor_     = false;
        gpStaticFrames_ = 0;
        gpPitchStatic_  = 0;

        const cine_math::CameraPose tgt = cine_math::evaluateFirstPersonPOV(
            ctx.actors[povActorIdx_], 0.0f, 0.0f, povFovDeg_, handheldStrength_, totalTimeSec_,
            &ctx, povActorIdx_);
        curPose_ = tgt;

        if (!wasActive) {
            if (!createScriptCam()) {
                stop();
                return false;
            }
        } else {
            applyCamTransform();
        }
        return true;
    }

    // Cycle order: Off (0) -> POV 1 (1) -> Director (2) -> POV 2 (3) -> ... -> POV N (N+1) -> Off
    // Supports both forward (dir >= 0, e.g. C) and backward (dir < 0, e.g. Shift+C) stepping.
    CineMode cycleMode(const cine_math::ShotContext& ctx, bool rotIsDegrees, int dir = +1) {
        const int n = std::max(0, ctx.actorCount);
        const int totalStates = (n > 0) ? (n + 2) : 2;  // 0=Off, 1=POV1, 2=Director, 3..n+1=POV2..POVn
        int curState = 0;
        if (mode_ == CineMode::Off) {
            curState = 0;
        } else if (mode_ == CineMode::Director) {
            curState = (n > 0) ? 2 : 1;
        } else {
            const int p = std::clamp(povActorIdx_, 0, std::max(0, n - 1));
            curState = (p == 0) ? 1 : (p + 2);
        }

        const int step = (dir < 0) ? -1 : +1;
        const int nextState = (curState + step + totalStates) % totalStates;
        if (nextState == 0) {
            stop();
        } else if (n == 0) {
            startDirector(ctx, rotIsDegrees);
        } else if (nextState == 1) {
            startPOV(0, ctx, rotIsDegrees);
        } else if (nextState == 2) {
            startDirector(ctx, rotIsDegrees);
        } else {
            startPOV(nextState - 2, ctx, rotIsDegrees);
        }
        return mode_;
    }

    void stop() {
        destroyScriptCam();
        nat::clearFocus();
        mode_           = CineMode::Off;
        verified_       = false;
        wasAnyClimax_   = false;
        haveGpRot_      = false;
        haveCursor_     = false;
        gpStaticFrames_ = 0;
        gpPitchStatic_  = 0;
    }

    // Manually cut to the next cinematic angle (or next POV actor in POV mode)
    void nextShot(const cine_math::ShotContext& ctx) {
        if (mode_ == CineMode::Director) {
            pickNewShot(ctx, false, true);
        } else if (mode_ == CineMode::FirstPersonPOV && ctx.actorCount > 1) {
            povActorIdx_    = (povActorIdx_ + 1) % ctx.actorCount;
            glanceYawRad_   = 0.0f;
            glancePitchRad_ = 0.0f;
        }
    }

    void adjustFov(float deltaDeg) {
        if (mode_ == CineMode::Director) {
            fovOffsetDeg_ = std::clamp(fovOffsetDeg_ + deltaDeg, -18.0f, 22.0f);
        } else if (mode_ == CineMode::FirstPersonPOV) {
            povFovDeg_ = std::clamp(povFovDeg_ + deltaDeg, 52.0f, 92.0f);
        }
    }

    void onWheelDelta(int wheelDelta) {
        if (mode_ == CineMode::Off || wheelDelta == 0) return;
        const float notches = std::clamp(static_cast<float>(wheelDelta) / 120.0f, -6.0f, 6.0f);
        if (mode_ == CineMode::Director) {
            distMult_ = std::clamp(distMult_ * std::pow(0.90f, notches), 0.55f, 2.20f);
        } else if (mode_ == CineMode::FirstPersonPOV) {
            povFovDeg_ = std::clamp(povFovDeg_ - notches * 2.5f, 52.0f, 92.0f);
        }
    }

    Cam  camHandle() const        { return cam_; }
    const cine_math::ShotSpec& currentShot() const { return currentShot_; }
    double   shotStartQpcSec() const  { return shotStartQpcSec_; }
    uint32_t shotSerial() const       { return shotSerial_; }
    bool     shotHardCut() const      { return shotHardCut_; }
    float    povFovDeg() const        { return povFovDeg_; }
    float    fovOffsetDeg() const     { return fovOffsetDeg_; }
    float    distMult() const         { return distMult_; }
    float    handheldStrength() const { return handheldStrength_; }
    float    lastWallMaxDist() const  { return lastWallMaxDist_; }
    const cine_math::CameraPose& currentPose() const { return curPose_; }

    void tick(float dtSec,
              const cine_math::ShotContext& ctx,
              bool rotIsDegrees,
              bool allowLookInput,
              Ped ignorePed = {},
              bool perFrameHookActive = false) {
        if (mode_ == CineMode::Off) return;

        rotIsDegrees_ = rotIsDegrees;
        const float dt = std::clamp(dtSec, 0.0005f, 0.10f);
        totalTimeSec_ += dt;

        // Verify camera handle is actually rendering (fallback to fly cam if needed)
        if (!verified_ && cam_ >= 0 && GetTickCount64() >= verifyAtTick_) {
            if (!nat::isCamRendering(cam_)) {
                destroyScriptCam();
                if (!tryNextCandidate()) {
                    stop();
                    return;
                }
            } else {
                verified_ = true;
            }
        }

        if (mode_ == CineMode::Director) {
            tickDirector(dt, ctx, ignorePed);
        } else if (mode_ == CineMode::FirstPersonPOV) {
            if (!perFrameHookActive) {
                tickPOV(dt, ctx, allowLookInput);
            } else if (ctx.actorCount <= 0) {
                stop();
                return;
            } else {
                povActorIdx_ = std::clamp(povActorIdx_, 0, ctx.actorCount - 1);
                curPose_.focusPos = ctx.actors[povActorIdx_].eyePos;
            }
        }

        if (!perFrameHookActive) {
            applyCamTransform();
        }
        nat::setFocusPosAndVel(Vector3{curPose_.focusPos.x, curPose_.focusPos.y, curPose_.focusPos.z},
                               Vector3{0.0f, 0.0f, 0.0f});
    }

private:
    float nextRand01() {
        rngState_ = rngState_ * 1664525u + 1013904223u;
        return static_cast<float>((rngState_ >> 8) & 0x00FFFFFFu) / 16777216.0f;
    }

    static double qpcSecondsLocal() {
        static double s_invFreq = []() {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return (f.QuadPart > 0) ? (1.0 / static_cast<double>(f.QuadPart)) : 0.0;
        }();
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * s_invFreq;
    }

    void pickNewShot(const cine_math::ShotContext& ctx, bool forceOrgasmCut, bool hardCut) {
        const CineShotType prevType = currentShot_.type;
        const int prevFocus         = currentShot_.focusActor;
        currentShot_ = cine_math::chooseNextShot(ctx, prevType, prevFocus, cutIntervalSec_,
                                                 nextRand01(), nextRand01(), forceOrgasmCut);
        shotElapsedSec_  = 0.0f;
        shotStartQpcSec_ = qpcSecondsLocal();
        shotHardCut_     = hardCut;
        ++shotSerial_;
        lastWallMaxDist_ = 1e6f;
        const cine_math::CameraPose ideal = cine_math::evaluateShotPose(
            ctx, currentShot_, 0.0f, distMult_, fovOffsetDeg_, handheldStrength_, totalTimeSec_);
        if (hardCut) {
            curPose_ = ideal;
        }
    }

    void tickDirector(float dt, const cine_math::ShotContext& ctx, Ped ignorePed) {
        shotElapsedSec_ += dt;

        // Instant Orgasm Hero Close-Up Cut when any actor enters climax
        if (climaxFocus_ && ctx.anyClimax && !wasAnyClimax_) {
            pickNewShot(ctx, true, true);
        } else if (wasAnyClimax_ && !ctx.anyClimax && currentShot_.isOrgasmCut) {
            // Smoothly hold for 2.2s of afterglow then cut back to an intimate/establishing shot
            if (shotElapsedSec_ > currentShot_.durationSec * 0.5f) {
                currentShot_.durationSec = std::min(currentShot_.durationSec, shotElapsedSec_ + 2.2f);
            }
        }
        wasAnyClimax_ = ctx.anyClimax;

        // Auto-cut on timer expiration (do not interrupt an active Orgasm Hero Cut mid-climax)
        const bool holdForClimax = (currentShot_.isOrgasmCut && ctx.anyClimax);
        if (!holdForClimax && shotElapsedSec_ >= currentShot_.durationSec) {
            pickNewShot(ctx, false, true);
        }

        cine_math::CameraPose tgt = cine_math::evaluateShotPose(
            ctx, currentShot_, shotElapsedSec_, distMult_, fovOffsetDeg_, handheldStrength_, totalTimeSec_);

        // Wall / geometry occlusion pullback via synchronous world-only LOS probe
        lastWallMaxDist_ = 1e6f;
        if (wallAvoid_) {
            const Vector3 from{tgt.focusPos.x, tgt.focusPos.y, tgt.focusPos.z};
            const Vector3 to{tgt.pos.x, tgt.pos.y, tgt.pos.z};
            const int probe = nat::startSyncLosProbe(from, to, 1 /* world geometry only */, ignorePed, 7);
            if (probe != 0) {
                bool hit = false;
                Vector3 endPos{}, surfNorm{};
                Entity hitEnt{};
                if (nat::getShapeTestResult(probe, hit, endPos, surfNorm, hitEnt, false) == 2 && hit &&
                    std::isfinite(endPos.x + endPos.y + endPos.z)) {
                    tgt.pos = cine_math::applyWallPullback(
                        tgt.focusPos, tgt.pos, true, cine_math::Vec3{endPos.x, endPos.y, endPos.z});
                    lastWallMaxDist_ = cine_math::length(tgt.pos - tgt.focusPos);
                    cine_math::dirToPitchYaw(tgt.focusPos - tgt.pos, tgt.pitchRad, tgt.yawRad);
                }
            }
        }

        // Smooth exponential tracking inside the shot
        const float posAlpha = cine_math::expAlpha(dt, 7.5f);
        const float rotAlpha = cine_math::expAlpha(dt, 8.5f);
        curPose_.pos      = cine_math::lerp(curPose_.pos, tgt.pos, posAlpha);
        curPose_.focusPos = cine_math::lerp(curPose_.focusPos, tgt.focusPos, posAlpha);
        curPose_.pitchRad = curPose_.pitchRad + (tgt.pitchRad - curPose_.pitchRad) * rotAlpha;
        curPose_.yawRad   = cine_math::lerpAngle(curPose_.yawRad, tgt.yawRad, rotAlpha);
        curPose_.rollRad  = curPose_.rollRad + (tgt.rollRad - curPose_.rollRad) * rotAlpha;
        curPose_.fovDeg   = curPose_.fovDeg + (tgt.fovDeg - curPose_.fovDeg) * cine_math::expAlpha(dt, 5.0f);
    }

    void tickPOV(float dt, const cine_math::ShotContext& ctx, bool allowLookInput) {
        if (ctx.actorCount <= 0) {
            stop();
            return;
        }
        povActorIdx_ = std::clamp(povActorIdx_, 0, ctx.actorCount - 1);

        // Optional bounded mouse-look glance while in First-Person POV
        float dYaw = 0.0f, dPitch = 0.0f;
        const Vector3 gpRot = nat::getGameplayCamRot(2);
        bool gpYawMoved = false, gpPitchMoved = false;
        if (haveGpRot_ && std::isfinite(gpRot.x + gpRot.z)) {
            const float rawDYaw   = cine_math::wrap180(toDeg(gpRot.z) - toDeg(lastGpRot_.z));
            const float rawDPitch = toDeg(gpRot.x) - toDeg(lastGpRot_.x);
            if (std::fabs(rawDYaw) > 1e-4f) {
                gpYawMoved = true;
                gpStaticFrames_ = 0;
                if (allowLookInput) dYaw += rawDYaw * kDeg2Rad;
            } else if (gpStaticFrames_ < 100) {
                ++gpStaticFrames_;
            }
            if (std::fabs(rawDPitch) > 1e-4f) {
                gpPitchMoved = true;
                gpPitchStatic_ = 0;
                if (allowLookInput) dPitch += rawDPitch * kDeg2Rad;
            } else if (gpPitchStatic_ < 100) {
                ++gpPitchStatic_;
            }
        }
        lastGpRot_ = gpRot;
        haveGpRot_ = true;

        int rawDx = 0, rawDy = 0;
        hooks::kb_filter::consumeRawMouse(rawDx, rawDy);
        const ULONGLONG rawAt   = hooks::kb_filter::g_lastRawMoveMs.load(std::memory_order_relaxed);
        const bool      rawLive = rawAt != 0 && (GetTickCount64() - rawAt < 2000ULL);
        POINT pt{};
        if (GetCursorPos(&pt)) {
            const bool needY = !gpYawMoved && gpStaticFrames_ >= 6;
            const bool needP = !gpPitchMoved && gpPitchStatic_ >= 2;
            if (rawLive && allowLookInput) {
                constexpr float kScale = 0.0028f;
                if (needY && std::abs(rawDx) < 2000) dYaw   -= static_cast<float>(rawDx) * kScale;
                if (needP && std::abs(rawDy) < 2000) dPitch -= static_cast<float>(rawDy) * kScale;
            } else if (haveCursor_ && (needY || needP) && allowLookInput) {
                const int dx = pt.x - lastCursor_.x;
                const int dy = pt.y - lastCursor_.y;
                if ((dx != 0 || dy != 0) && std::abs(dx) < 350 && std::abs(dy) < 350) {
                    HWND fg = GetForegroundWindow();
                    DWORD fgPid = 0;
                    if (fg != nullptr && GetWindowThreadProcessId(fg, &fgPid) != 0 && fgPid == GetCurrentProcessId()) {
                        constexpr float kScale = 0.0028f;
                        if (needY) dYaw   -= static_cast<float>(dx) * kScale;
                        if (needP) dPitch -= static_cast<float>(dy) * kScale;
                    }
                }
            }
            lastCursor_ = pt;
            haveCursor_ = true;
        }

        glanceYawRad_   = std::clamp(glanceYawRad_ + dYaw,     -1.65f, 1.65f);
        glancePitchRad_ = std::clamp(glancePitchRad_ + dPitch, -1.28f, 1.35f);

        const cine_math::CameraPose tgt = cine_math::evaluateFirstPersonPOV(
            ctx.actors[povActorIdx_], glanceYawRad_, glancePitchRad_, povFovDeg_, handheldStrength_, totalTimeSec_,
            &ctx, povActorIdx_);

        // High-responsiveness damped head tracking (eliminates high-frequency neck jitter)
        const float posAlpha = cine_math::expAlpha(dt, 18.0f);
        const float rotAlpha = cine_math::expAlpha(dt, 14.0f);
        curPose_.pos      = cine_math::lerp(curPose_.pos, tgt.pos, posAlpha);
        curPose_.focusPos = tgt.focusPos;
        curPose_.pitchRad = curPose_.pitchRad + (tgt.pitchRad - curPose_.pitchRad) * rotAlpha;
        curPose_.yawRad   = cine_math::lerpAngle(curPose_.yawRad, tgt.yawRad, rotAlpha);
        curPose_.rollRad  = curPose_.rollRad + (tgt.rollRad - curPose_.rollRad) * rotAlpha;
        curPose_.fovDeg   = curPose_.fovDeg + (tgt.fovDeg - curPose_.fovDeg) * cine_math::expAlpha(dt, 8.0f);
    }

    float toGameAngle(float rad) const { return rotIsDegrees_ ? (rad * kRad2Deg) : rad; }
    float toDeg(float gameAngle) const { return rotIsDegrees_ ? gameAngle : (gameAngle * kRad2Deg); }

    void applyCamTransform() {
        if (cam_ < 0) return;
        nat::setCamCoord(cam_, Vector3{curPose_.pos.x, curPose_.pos.y, curPose_.pos.z}, false);
        nat::setCamRot(cam_, Vector3{toGameAngle(curPose_.pitchRad), toGameAngle(curPose_.rollRad), toGameAngle(curPose_.yawRad)}, 2, false);
        nat::setCamFov(cam_, curPose_.fovDeg);
        nat::setCamNearClip(cam_, (mode_ == CineMode::FirstPersonPOV) ? 0.02f : 0.15f);
    }

    bool createScriptCam() {
        candidates_[0] = joaat("DEFAULT_SCRIPTED_CAMERA");
        candidates_[1] = joaat("DEFAULT_SCRIPTED_FLY_CAMERA");
        candidateIdx_  = 0;
        verified_      = false;
        return tryNextCandidate();
    }

    bool tryNextCandidate() {
        while (candidateIdx_ < 2) {
            const Hash h = candidates_[candidateIdx_++];
            const Cam  c = nat::createCamera(h, false);
            if (c < 0) continue;
            cam_ = c;
            nat::setCamActive(cam_, true);
            applyCamTransform();
            nat::renderScriptCams(true, false, 0, true, false, 0);
            verifyAtTick_ = GetTickCount64() + 350ULL;
            verified_     = false;
            return true;
        }
        return false;
    }

    void destroyScriptCam() {
        if (cam_ >= 0) {
            if (nat::doesCamExist(cam_)) {
                nat::setCamActive(cam_, false);
                nat::destroyCam(cam_, false);
            }
            cam_ = -1;
        }
        nat::renderScriptCams(false, false, 0, true, false, 0);
    }

    CineMode  mode_         = CineMode::Off;
    int       povActorIdx_  = 0;
    bool      rotIsDegrees_ = false;
    bool      verified_     = false;
    Cam       cam_          = -1;
    Hash      candidates_[2] = {};
    int       candidateIdx_  = 0;
    ULONGLONG verifyAtTick_  = 0;

    // Director settings & state
    float               cutIntervalSec_   = 9.0f;
    bool                climaxFocus_      = true;
    float               handheldStrength_ = 0.70f;
    bool                wallAvoid_        = true;
    cine_math::ShotSpec currentShot_{};
    float               shotElapsedSec_   = 0.0f;
    double              shotStartQpcSec_  = 0.0;
    uint32_t            shotSerial_       = 0;
    bool                shotHardCut_      = true;
    float               lastWallMaxDist_  = 1e6f;
    float               totalTimeSec_     = 0.0f;
    float               fovOffsetDeg_     = 0.0f;
    float               distMult_         = 1.0f;
    bool                wasAnyClimax_     = false;
    uint32_t            rngState_         = 0xC1FE2026u;

    // POV glance state
    float   glanceYawRad_   = 0.0f;
    float   glancePitchRad_ = 0.0f;
    float   povFovDeg_      = 68.0f;
    Vector3 lastGpRot_{};
    bool    haveGpRot_      = false;
    POINT   lastCursor_{};
    bool    haveCursor_     = false;
    int     gpStaticFrames_ = 0;
    int     gpPitchStatic_  = 0;

    // Current smoothed camera pose
    cine_math::CameraPose curPose_{};
};

#endif  // _WIN32 && !OSTIM_CINE_MATH_ONLY

}  // namespace ostim
