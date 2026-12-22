// src/facial_engine.h — Native Rockstar FaceEngine DOF driver (via crExpressions::ProcessAll 0x0011B580)
// + 4-layer OStim facial expression resolver (override > event > gaze > underlying),
// smooth per-ped interpolation, procedural blinking, lip-bite wave, vocal pulses & fallback GTA VI mood.
#pragma once
#include "diag_switch.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

#include "natives.h"

namespace ostim {

// ============================================================================
//  Native Rockstar FaceEngine Lock-Free DOF Driver (crExpressions::ProcessAll)
//  - Zero heap allocations, zero thread_local (.tls), pure-C SEH hot path
//  - Supports up to 8 simultaneous actors (same limit as skel::kMaxActors)
// ============================================================================
namespace face_driver {

static constexpr int      kMaxActors              = 8;  // must equal skel::kMaxActors (asserted in OStimGTA.cpp)
static constexpr uint32_t kTrackFacialTranslation = 0x364D3BDBu;  // joaat("facialtranslation")
static constexpr uint32_t kTrackGenericControl    = 0x2DEEFADDu;  // joaat("genericcontrol")
static constexpr uint32_t kTrackBoneRotation      = 0x98E1750Cu;  // crFrame bone rotation quaternion (fmt 0)
static constexpr uint32_t kDofJawVec2             = 0xFFA72C3Eu;  // Vec2 [x, y], negative Y opens jaw
static constexpr uint32_t kDofEyeLookL            = 0x1DD10849u;  // Vec2 [yaw(+left), pitch(+up)] left eye gaze
static constexpr uint32_t kDofEyeLookR            = 0x64495675u;  // Vec2 [yaw(+left), pitch(+up)] right eye gaze
static constexpr uint32_t kFaceEnableControls[2]  = {0xFA019324u, 0x37FA9CFDu};
static constexpr float    kStageBlendMs           = 450.0f;
static constexpr float    kPi                     = 3.14159265358979323846f;
static constexpr float    kTau                    = 6.28318530717958647692f;

// Verified crFrameData 12-byte DOF table entry (crFrame::FindDof 0x1401CFE60)
struct CrFrameDofEntry {
    uint32_t idHash;
    uint32_t trackType;
    uint8_t  format;
    uint8_t  pad;
    uint16_t dwordOffset;
};
static_assert(sizeof(CrFrameDofEntry) == 12, "CrFrameDofEntry must be 12 bytes");

enum class FaceMood : uint8_t {
    Idle            = 0,
    Kiss            = 1,
    OralFemaleGiver = 2,
    OralMaleGiver   = 3,
    OralReceiver    = 4,
    Slow            = 5,
    Fast            = 6,
    Climax          = 7,
    Afterglow       = 8,
};

enum class VocalKind : uint8_t {
    None   = 0,
    Moan   = 1,
    Kiss   = 2,
    Climax = 3,
    Laugh  = 4,
};

// 19 unified facial channels expanded into 42 FacialTranslation DOFs + 2 GenericControl flags = 44 DOFs.
struct FacePose {
    float jaw_y           = 0.0f;
    float eye_lid         = 0.0f;
    float eye_squint      = 0.0f;
    float brow_inner      = 0.0f;
    float brow_furrow     = 0.0f;
    float cheek_lift      = 0.0f;
    float nose_tension    = 0.0f;
    float lip_funnel      = 0.0f;
    float lip_push        = 0.0f;
    float lip_pucker      = 0.0f;
    float lip_smile       = 0.0f;
    float mouth_stretch_l = 0.0f;
    float mouth_stretch_r = 0.0f;
    float upper_lip_part  = 0.0f;
    float lower_lip_part  = 0.0f;
    float mouth_shape_a   = 0.0f;
    float mouth_shape_b   = 0.0f;
    float lip_bite        = 0.0f;
    float lip_seal        = 0.0f;

    static FacePose lerp(const FacePose& a, const FacePose& b, float t) {
        const float u = std::clamp(t, 0.0f, 1.0f);
        auto m = [u](float x, float y) { return x + (y - x) * u; };
        FacePose r{};
        r.jaw_y           = m(a.jaw_y,           b.jaw_y);
        r.eye_lid         = m(a.eye_lid,         b.eye_lid);
        r.eye_squint      = m(a.eye_squint,      b.eye_squint);
        r.brow_inner      = m(a.brow_inner,      b.brow_inner);
        r.brow_furrow     = m(a.brow_furrow,     b.brow_furrow);
        r.cheek_lift      = m(a.cheek_lift,      b.cheek_lift);
        r.nose_tension    = m(a.nose_tension,    b.nose_tension);
        r.lip_funnel      = m(a.lip_funnel,      b.lip_funnel);
        r.lip_push        = m(a.lip_push,        b.lip_push);
        r.lip_pucker      = m(a.lip_pucker,      b.lip_pucker);
        r.lip_smile       = m(a.lip_smile,       b.lip_smile);
        r.mouth_stretch_l = m(a.mouth_stretch_l, b.mouth_stretch_l);
        r.mouth_stretch_r = m(a.mouth_stretch_r, b.mouth_stretch_r);
        r.upper_lip_part  = m(a.upper_lip_part,  b.upper_lip_part);
        r.lower_lip_part  = m(a.lower_lip_part,  b.lower_lip_part);
        r.mouth_shape_a   = m(a.mouth_shape_a,   b.mouth_shape_a);
        r.mouth_shape_b   = m(a.mouth_shape_b,   b.mouth_shape_b);
        r.lip_bite        = m(a.lip_bite,        b.lip_bite);
        r.lip_seal        = m(a.lip_seal,        b.lip_seal);
        return r;
    }

    struct DofVal {
        uint32_t id;
        float    val;
    };

    // Exact 41 verified FacialTranslation scalar DOFs (33 primary + 8 extra).
    void fillScalars(DofVal out[41]) const {
        out[0]  = {0x3CAA0E93u, eye_lid};
        out[1]  = {0xA2DB6D0Au, eye_lid};
        out[2]  = {0x91D29CB2u, eye_squint};
        out[3]  = {0x9DEFBF9Bu, eye_squint};
        out[4]  = {0x0F6B4EC1u, brow_inner};
        out[5]  = {0x5992383Au, brow_inner};
        out[6]  = {0x1EE05830u, brow_furrow};
        out[7]  = {0x1F12B8C4u, brow_furrow};
        out[8]  = {0xD280E051u, cheek_lift};
        out[9]  = {0xD94D3CADu, cheek_lift};
        out[10] = {0xD5FD2521u, nose_tension};
        out[11] = {0xDDC94A1Cu, nose_tension};
        out[12] = {0xEC2033EFu, lip_funnel};
        out[13] = {0x8004659Du, lip_funnel};
        out[14] = {0xC560CD5Au, lip_funnel};
        out[15] = {0x3CCC960Bu, lip_funnel};
        out[16] = {0x2D4DB96Cu, lip_push};
        out[17] = {0x7B67F060u, lip_push};
        out[18] = {0xFAD2D740u, lip_push};
        out[19] = {0xFE27E5DDu, lip_push};
        out[20] = {0xEA1ACBAFu, lip_pucker};
        out[21] = {0xC20A6996u, lip_pucker};
        out[22] = {0xBC11FCBEu, lip_pucker};
        out[23] = {0x19D649D2u, lip_pucker};
        out[24] = {0x922D157Au, lip_smile};
        out[25] = {0xDAA5FD3Fu, lip_smile};
        out[26] = {0xD7BEE4C8u, mouth_stretch_l};
        out[27] = {0xDC5215F2u, mouth_stretch_r};
        out[28] = {0x69C86D97u, upper_lip_part};
        out[29] = {0x9E7C5DA4u, upper_lip_part};
        out[30] = {0x3F1E068Au, lower_lip_part};
        out[31] = {0x56833078u, lower_lip_part};
        out[32] = {0xD04D851Cu, mouth_shape_a};
        out[33] = {0xB4DA2A8Bu, mouth_shape_b};
        out[34] = {0x993E9DFDu, lip_bite};
        out[35] = {0xA5B32220u, lip_bite};
        out[36] = {0x960E1EE5u, -0.78f * lip_bite};
        out[37] = {0x2B0AAF63u, lip_seal};
        out[38] = {0x5919A1A2u, lip_seal};
        out[39] = {0x7C41602Eu, lip_seal};
        out[40] = {0x9443172Bu, lip_seal};
    }
};

// Facial layer resolved from data\facial expressions\*.json (see facial_expressions.h).
// Weights are 0..1 per OStim slot; 0 = no JSON expression owns that slot, so the procedural mood is untouched.
struct ExprLayer {
    FacePose pose{};
    float    wEmotion       = 0.0f;
    float    wMouth         = 0.0f;
    float    wLid           = 0.0f;
    float    wBrow          = 0.0f;
    float    wBall          = 0.0f;
    float    eyePitch       = 0.0f;  // -1..1 (+up), same convention as lookPitch
    float    eyeYaw         = 0.0f;  // -1..1 (+left), same convention as lookYaw
    float    tongueOut      = 0.0f;
    float    ballBeatsGaze  = 0.0f;  // 1 = eyes owned by an event/override expression (higher layer than scene gaze)

    static ExprLayer lerp(const ExprLayer& a, const ExprLayer& b, float t) {
        const float u = std::clamp(t, 0.0f, 1.0f);
        auto m = [u](float x, float y) { return x + (y - x) * u; };
        ExprLayer r{};
        r.pose          = FacePose::lerp(a.pose, b.pose, u);
        r.wEmotion      = m(a.wEmotion,      b.wEmotion);
        r.wMouth        = m(a.wMouth,        b.wMouth);
        r.wLid          = m(a.wLid,          b.wLid);
        r.wBrow         = m(a.wBrow,         b.wBrow);
        r.wBall         = m(a.wBall,         b.wBall);
        r.eyePitch      = m(a.eyePitch,      b.eyePitch);
        r.eyeYaw        = m(a.eyeYaw,        b.eyeYaw);
        r.tongueOut     = m(a.tongueOut,     b.tongueOut);
        r.ballBeatsGaze = m(a.ballBeatsGaze, b.ballBeatsGaze);
        return r;
    }
};
static constexpr float kExprBlend     = 0.60f;  // share of a JSON-owned slot; the rest keeps the procedural beat/breathing
static constexpr float kExprKissMouth = 0.35f;  // kissing lips stay mostly sealed so mouths do not clip
static constexpr float kExprUpdateMs  = 50.0f;  // script thread pushes expressions at 20 Hz

struct ActorFaceParams {
    bool      isFemale             = true;
    FaceMood  curMood              = FaceMood::Idle;
    FaceMood  prevMood             = FaceMood::Idle;
    float     curOralOpen          = 0.0f;
    float     prevOralOpen         = 0.0f;
    float     excitement01         = 0.0f;
    float     speed                = 1.0f;
    float     intensity            = 1.0f;
    float     phaseOffset          = 0.0f;
    uint64_t  transitionMs         = 0;
    uint64_t  sceneStartMs         = 0;
    uint64_t  climaxStartMs        = 0;
    float     climaxDurationSec    = 5.0f;
    uint64_t  afterglowStartMs     = 0;
    float     afterglowDurationSec = 7.5f;
    float     stamina01            = 1.0f;
    bool      ahegaoEnabled        = true;
    float     eyeYaw               = 0.0f;  // -1..1 (+left)
    float     eyePitch             = 0.0f;  // -1..1 (+up)
    bool      eyeGazeActive        = false; // true when Auto-Eye Contact, scene gaze, or climax eye-roll owns eyes
    ExprLayer exprPrev{};
    ExprLayer exprCur{};
    uint64_t  exprMs               = 0;
};

// Slot state: 0 = Inactive, 1 = Active, 2 = ResetPending (writes zeroed DOFs once on scene end)
struct alignas(64) ActorFaceSlot {
    std::atomic<uintptr_t> skelObj{0};
    std::atomic<uint8_t>   state{0};
    std::atomic<uint32_t>  seq{0};
    ActorFaceParams        params{};

    std::atomic<uint64_t>  vocalStartMs{0};
    std::atomic<uint8_t>   vocalKind{0};

    std::atomic<uint64_t>  hits{0};
    std::atomic<uint32_t>  lastDofs{0};
};

inline ActorFaceSlot          g_slots[kMaxActors];
inline std::atomic<bool>      g_enabled{false};
inline std::atomic<int>       g_liveSlots{0};
inline std::atomic<uint32_t>  g_faults{0};

inline float smoothstep01(float x) {
    const float u = std::clamp(x, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

inline float posMod(float x, float m) {
    const float r = std::fmod(x, m);
    return (r < 0.0f) ? (r + m) : r;
}

// Smooth periodic natural blink (0.0 open -> 1.0 closed) with actor-staggered period.
inline float naturalBlink(float tSec, float periodSec, float phaseOffsetSec) {
    const float u = posMod(tSec + phaseOffsetSec, periodSec) / 0.19f;
    if (u >= 1.0f) return 0.0f;
    const float s = std::sin(u * kPi);
    return s * s;
}

// Periodic natural lower-lip bite wave (0..1, holds gently ~1.9s every ~10.5-13s).
inline float lipBiteWave(float tSec, float periodSec, float phaseSec) {
    const float u = posMod(tSec + phaseSec, periodSec);
    if (u > 2.4f) return 0.0f;
    if (u < 0.45f) return smoothstep01(u / 0.45f);
    if (u > 1.85f) return smoothstep01((2.4f - u) / 0.55f);
    return 1.0f;
}

// Real-time vocal envelope: 160ms attack, 890ms decay (1800ms for Climax).
inline void evalVocalPulse(const ActorFaceSlot& slot, uint64_t nowMs, float& outEnv, VocalKind& outKind) {
    outEnv  = 0.0f;
    outKind = VocalKind::None;
    const uint64_t startMs = slot.vocalStartMs.load(std::memory_order_acquire);
    if (startMs == 0 || nowMs < startMs) return;
    const uint8_t rawKind = slot.vocalKind.load(std::memory_order_relaxed);
    if (rawKind == 0) return;

    const VocalKind kind    = static_cast<VocalKind>(rawKind);
    const float     dtMs    = static_cast<float>(nowMs - startMs);
    const float     attack  = 160.0f;
    const float     decay   = (kind == VocalKind::Climax) ? 1800.0f : 890.0f;
    if (dtMs >= attack + decay) return;

    outKind = kind;
    if (dtMs < attack) {
        outEnv = smoothstep01(dtMs / attack);
    } else {
        outEnv = 1.0f - smoothstep01((dtMs - attack) / decay);
    }
}

// Blends the JSON expression layer over a procedural mood pose.
//  - oral givers keep the mood's mouth geometry untouched (jaw opening accuracy)
//  - moan/climax/laugh pulses can be strengthened but never weakened by JSON; kiss pulses restore the mood's lips
//  - lip-bite waves keep their closed mouth, blinks always win
inline void applyExprLayer(FacePose& pose, const ExprLayer& e, FaceMood mood, float vocalEnv, VocalKind vocalKind, float blink) {
    if (e.wEmotion + e.wMouth + e.wLid + e.wBrow <= 0.0f) return;
    const bool  isOral = (mood == FaceMood::OralFemaleGiver || mood == FaceMood::OralMaleGiver);
    const float kissK  = (vocalKind == VocalKind::Kiss) ? vocalEnv : 0.0f;
    const float pulseK = (vocalKind == VocalKind::Kiss) ? 0.0f : vocalEnv;

    const float biteK = std::clamp(1.0f - pose.lip_bite / 0.30f, 0.0f, 1.0f);
    const float wMouth = isOral ? 0.0f
                       : std::max(e.wMouth, 0.5f * e.wEmotion) * biteK *
                             ((mood == FaceMood::Kiss) ? kExprKissMouth : kExprBlend);
    const float wSmile = std::max(e.wEmotion, 0.5f * e.wMouth) * kExprBlend;
    const float wLid   = e.wLid * kExprBlend;
    const float wSqnt  = std::max(e.wLid, 0.5f * e.wEmotion) * kExprBlend;
    const float wBrow  = std::max(e.wBrow, 0.5f * e.wEmotion) * kExprBlend;

    auto mix = [](float m, float j, float w) { return m + (j - m) * std::clamp(w, 0.0f, 1.0f); };
    auto mixPulse = [&](float m, float j, float w) {
        const float r = mix(m, j, w);
        const float strong = (std::fabs(r) >= std::fabs(m)) ? r : m;
        return mix(mix(r, strong, pulseK), m, kissK);
    };

    pose.jaw_y           = mixPulse(pose.jaw_y,           e.pose.jaw_y,           wMouth);
    pose.lip_funnel      = mixPulse(pose.lip_funnel,      e.pose.lip_funnel,      wMouth);
    pose.lip_push        = mixPulse(pose.lip_push,        e.pose.lip_push,        wMouth);
    pose.lip_pucker      = mixPulse(pose.lip_pucker,      e.pose.lip_pucker,      wMouth);
    pose.mouth_stretch_l = mixPulse(pose.mouth_stretch_l, e.pose.mouth_stretch_l, wMouth);
    pose.mouth_stretch_r = mixPulse(pose.mouth_stretch_r, e.pose.mouth_stretch_r, wMouth);
    pose.upper_lip_part  = mixPulse(pose.upper_lip_part,  e.pose.upper_lip_part,  wMouth);
    pose.lower_lip_part  = mixPulse(pose.lower_lip_part,  e.pose.lower_lip_part,  wMouth);
    pose.mouth_shape_a   = mixPulse(pose.mouth_shape_a,   e.pose.mouth_shape_a,   wMouth);
    pose.mouth_shape_b   = mixPulse(pose.mouth_shape_b,   e.pose.mouth_shape_b,   wMouth);
    pose.lip_bite        = mix(pose.lip_bite, e.pose.lip_bite, wMouth);
    pose.lip_seal        = mix(mix(pose.lip_seal, e.pose.lip_seal, wMouth), pose.lip_seal, kissK);
    if (!isOral) pose.lip_smile = mixPulse(pose.lip_smile, e.pose.lip_smile, wSmile);
    pose.cheek_lift      = mixPulse(pose.cheek_lift,      e.pose.cheek_lift,      wSmile);
    pose.nose_tension    = mix(pose.nose_tension, e.pose.nose_tension, wSmile);
    pose.eye_squint      = mix(pose.eye_squint,   e.pose.eye_squint,   wSqnt);
    pose.brow_inner      = mix(pose.brow_inner,   e.pose.brow_inner,   wBrow);
    pose.brow_furrow     = mix(pose.brow_furrow,  e.pose.brow_furrow,  wBrow);
    pose.eye_lid         = std::clamp(std::min(mix(pose.eye_lid, e.pose.eye_lid, wLid), -blink), -1.0f, 0.0f);
}

// Computes normalized eye-gaze pitch (+up) and yaw (+left) from an actor's head frame toward a world target.
// Returns true if the target is comfortably within natural eye-tracking field of view.
inline bool computeAutoEyeContact(const float headPos[3],
                                  const float headFwd[3],
                                  const float headUp[3],
                                  const float targetPos[3],
                                  float& outPitch,
                                  float& outYaw) {
    outPitch = 0.0f;
    outYaw   = 0.0f;
    const float dx = targetPos[0] - headPos[0];
    const float dy = targetPos[1] - headPos[1];
    const float dz = targetPos[2] - headPos[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (!std::isfinite(d2) || d2 < (0.08f * 0.08f) || d2 > (2.60f * 2.60f)) return false;

    const float invD = 1.0f / std::sqrt(d2);
    const float dir[3] = {dx * invD, dy * invD, dz * invD};

    // Orthonormalize head basis: fwd, up, left = up x fwd
    float fLen = std::sqrt(headFwd[0] * headFwd[0] + headFwd[1] * headFwd[1] + headFwd[2] * headFwd[2]);
    float uLen = std::sqrt(headUp[0] * headUp[0] + headUp[1] * headUp[1] + headUp[2] * headUp[2]);
    if (fLen < 1e-4f || uLen < 1e-4f) return false;
    const float f[3] = {headFwd[0] / fLen, headFwd[1] / fLen, headFwd[2] / fLen};
    const float uRaw[3] = {headUp[0] / uLen, headUp[1] / uLen, headUp[2] / uLen};
    // left = up x fwd (right-handed GTA world: +Z up, +Y fwd -> +Z x +Y = -X = left!)
    float l[3] = {
        uRaw[1] * f[2] - uRaw[2] * f[1],
        uRaw[2] * f[0] - uRaw[0] * f[2],
        uRaw[0] * f[1] - uRaw[1] * f[0],
    };
    const float lLen = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
    if (lLen < 1e-4f) return false;
    l[0] /= lLen; l[1] /= lLen; l[2] /= lLen;
    // true up = fwd x left
    const float u[3] = {
        f[1] * l[2] - f[2] * l[1],
        f[2] * l[0] - f[0] * l[2],
        f[0] * l[1] - f[1] * l[0],
    };

    const float fwdDot  = dir[0] * f[0] + dir[1] * f[1] + dir[2] * f[2];
    const float leftDot = dir[0] * l[0] + dir[1] * l[1] + dir[2] * l[2];
    const float upDot   = dir[0] * u[0] + dir[1] * u[1] + dir[2] * u[2];
    if (fwdDot < 0.05f) return false;

    const float dist = std::sqrt(d2);
    const float wFov  = smoothstep01((fwdDot - 0.05f) / 0.33f);
    const float wDist = 1.0f - smoothstep01((dist - 1.80f) / 1.00f);
    const float w     = wFov * wDist;

    constexpr float kMaxEyeYawRad   = 0.77f;  // calibrated to GTA VI kDofEyeLookL/R (0.334 -> 0.256 rad)
    constexpr float kMaxEyePitchRad = 0.51f;  // calibrated to GTA VI kDofEyeLookL/R (0.055 -> 0.028 rad)
    const float yawRad   = std::atan2(leftDot, fwdDot);
    const float pitchRad = std::atan2(upDot, std::sqrt(fwdDot * fwdDot + leftDot * leftDot));
    outYaw   = std::clamp(yawRad / kMaxEyeYawRad, -0.95f, 0.95f) * w;
    outPitch = std::clamp(pitchRad / kMaxEyePitchRad, -0.85f, 0.95f) * w;
    return w > 0.01f;
}

inline FacePose evalMoodPose(const ActorFaceParams& p,
                             FaceMood mood,
                             float oralOpen,
                             float animT,
                             float vocalEnv,
                             VocalKind vocalKind,
                             const ExprLayer& expr = ExprLayer{},
                             uint64_t nowMs = 0) {
    const bool  isFemale = p.isFemale;
    const float exc01    = std::clamp(p.excitement01, 0.0f, 1.0f);
    const float spdNorm  = std::clamp((p.speed - 0.6f) / 1.4f, 0.0f, 1.0f);
    const float fatigue  = 1.0f - std::clamp(p.stamina01, 0.0f, 1.0f);
    const float ph       = p.phaseOffset;

    // Pre-climax "edge" tension ramp (78%..100% excitement)
    const float edge     = smoothstep01((exc01 - 0.78f) / 0.22f);
    const float tremor   = 0.5f + 0.5f * std::sin(animT * kTau * 4.35f + ph * 1.9f);

    const float beatHz = (mood == FaceMood::Climax)    ? 1.95f
                       : (mood == FaceMood::Afterglow) ? (0.38f + 0.14f * fatigue)
                       : (mood == FaceMood::Fast)      ? (1.35f + 0.25f * edge)
                                                       : (0.72f + 0.22f * edge + 0.12f * fatigue);
    const float beat  = 0.5f + 0.5f * std::sin(animT * kTau * beatHz + ph);
    const float slow  = 0.5f + 0.5f * std::sin(animT * kTau * 0.17f + (isFemale ? 0.4f : 2.1f) + ph);
    const float asym  = std::sin(animT * kTau * 0.11f + ph * 2.3f);  // gentle organic L/R asymmetry
    const float blink = naturalBlink(animT, isFemale ? 3.7f : 4.3f, (isFemale ? 0.8f : 2.3f) + ph * 0.7f);

    const bool  isKissVocal  = (vocalKind == VocalKind::Kiss);
    const bool  isLaughVocal = (vocalKind == VocalKind::Laugh);
    const float moanEnv      = isKissVocal ? 0.0f : vocalEnv;

    FacePose pose{};
    switch (mood) {
    case FaceMood::Idle: {
        // Soft sensual gaze + natural blinking + gentle warmth scaled slightly by excitement & breathing.
        float eye = -(0.12f + 0.14f * exc01 + 0.08f * slow + 0.06f * fatigue);
        eye = std::min(eye, -blink);
        const float peak = std::clamp(0.30f * exc01 + 0.55f * moanEnv, 0.0f, 1.0f);
        pose.jaw_y           = -(0.04f * exc01 + 0.08f * moanEnv + 0.03f * fatigue * beat);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = 0.06f + 0.10f * exc01 + 0.10f * peak;
        pose.brow_inner      = isFemale ? (0.10f + 0.10f * slow + 0.08f * peak) : (0.04f * slow);
        pose.brow_furrow     = 0.04f + 0.08f * exc01;
        pose.cheek_lift      = 0.10f + 0.08f * slow + 0.12f * (isLaughVocal ? vocalEnv : 0.0f);
        pose.nose_tension    = 0.02f * exc01;
        pose.lip_funnel      = 0.04f * peak;
        pose.lip_smile       = (isFemale ? 0.18f : 0.10f) + 0.08f * slow + 0.14f * (isLaughVocal ? vocalEnv : 0.0f);
        pose.mouth_stretch_l = 0.08f + 0.06f * slow;
        pose.mouth_stretch_r = 0.08f + 0.06f * slow;
        pose.upper_lip_part  = 0.05f * peak + 0.03f * fatigue * beat;
        pose.lower_lip_part  = 0.04f * peak + 0.03f * fatigue * beat;
        break;
    }
    case FaceMood::Kiss: {
        const float kissPulse = std::clamp(0.65f + 0.35f * beat + 0.25f * (isKissVocal ? vocalEnv : 0.0f), 0.0f, 1.0f);
        float eye = -(0.82f + 0.14f * slow);
        if (blink > 0.01f) eye = std::min(eye, -blink);
        pose.jaw_y           = -0.02f * moanEnv;
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = 0.22f + 0.10f * kissPulse;
        pose.brow_inner      = isFemale ? (0.22f + 0.12f * slow) : (0.08f + 0.08f * slow);
        pose.brow_furrow     = 0.14f + 0.10f * kissPulse;
        pose.cheek_lift      = 0.18f + 0.10f * kissPulse + 0.14f * (isLaughVocal ? vocalEnv : 0.0f);
        pose.nose_tension    = 0.04f;
        pose.lip_funnel      = (isFemale ? 0.56f : 0.46f) * (0.85f + 0.15f * kissPulse);
        pose.lip_push        = (isFemale ? 0.40f : 0.34f) * (0.85f + 0.15f * kissPulse);
        pose.lip_pucker      = 0.18f + 0.08f * kissPulse;
        pose.lip_smile       = 0.20f + 0.10f * slow + 0.18f * (isLaughVocal ? vocalEnv : 0.0f);
        pose.mouth_stretch_l = 0.10f + 0.08f * slow;
        pose.mouth_stretch_r = 0.10f + 0.08f * slow;
        pose.mouth_shape_a   = 0.04f;
        pose.mouth_shape_b   = 0.04f;
        pose.lip_seal        = 0.72f;
        break;
    }
    case FaceMood::OralFemaleGiver: {
        const float w = std::clamp(oralOpen > 0.005f ? oralOpen : 1.0f, 0.0f, 1.25f);
        float eye = -(0.22f + 0.20f * beat + 0.12f * slow);
        eye = std::min(eye, -blink);
        pose.jaw_y           = std::clamp(-1.00f * w, -1.0f, 0.0f);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = 0.14f + 0.14f * beat;
        pose.brow_inner      = 0.26f + 0.16f * beat;
        pose.brow_furrow     = 0.16f + 0.12f * beat;
        pose.cheek_lift      = 0.14f + 0.08f * beat;
        pose.nose_tension    = 0.05f + 0.05f * beat;
        pose.lip_funnel      = std::clamp(0.36f * w, -1.0f, 1.0f);
        pose.lip_pucker      = 0.0f;
        pose.mouth_stretch_l = std::clamp(0.45f * w, -1.0f, 1.0f);
        pose.mouth_stretch_r = std::clamp(0.45f * w, -1.0f, 1.0f);
        pose.upper_lip_part  = std::clamp(0.65f * w, -1.0f, 1.0f);
        pose.lower_lip_part  = std::clamp(0.80f * w, -1.0f, 1.0f);
        pose.mouth_shape_a   = std::clamp(0.18f * w, -1.0f, 1.0f);
        pose.mouth_shape_b   = std::clamp(0.16f * w, -1.0f, 1.0f);
        pose.lip_seal        = 0.0f;
        break;
    }
    case FaceMood::OralMaleGiver: {
        const float w    = std::clamp(oralOpen > 0.005f ? oralOpen : 1.0f, 0.0f, 1.25f);
        const float lick = 0.72f + 0.28f * beat;
        float eye = -(0.42f + 0.28f * beat + 0.14f * slow);
        eye = std::min(eye, -blink);
        pose.jaw_y           = std::clamp(-0.42f * w * lick, -1.0f, 0.0f);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = 0.18f + 0.16f * beat;
        pose.brow_inner      = 0.14f + 0.12f * beat;
        pose.brow_furrow     = 0.22f + 0.14f * beat;
        pose.cheek_lift      = 0.14f + 0.10f * beat;
        pose.nose_tension    = 0.06f + 0.05f * beat;
        pose.lip_funnel      = std::clamp(0.58f * w * lick, -1.0f, 1.0f);
        pose.lip_push        = std::clamp(0.30f * w * lick, -1.0f, 1.0f);
        pose.lip_pucker      = std::clamp(0.24f * w * lick, -1.0f, 1.0f);
        pose.mouth_stretch_l = std::clamp(0.12f * w, -1.0f, 1.0f);
        pose.mouth_stretch_r = std::clamp(0.12f * w, -1.0f, 1.0f);
        pose.upper_lip_part  = std::clamp(0.18f * w * lick, -1.0f, 1.0f);
        pose.lower_lip_part  = std::clamp(0.28f * w * lick, -1.0f, 1.0f);
        pose.mouth_shape_a   = std::clamp(0.20f * w * lick, -1.0f, 1.0f);
        pose.mouth_shape_b   = std::clamp(0.18f * w * lick, -1.0f, 1.0f);
        break;
    }
    case FaceMood::OralReceiver: {
        const float peak = std::clamp(0.40f * beat + 0.50f * moanEnv + 0.20f * exc01 + 0.14f * edge, 0.0f, 1.0f);
        const float bite = lipBiteWave(animT, 11.5f, 4.0f + ph) * std::clamp(1.0f - moanEnv * 1.2f - 0.5f * edge, 0.0f, 1.0f);
        float eye = -(0.38f + 0.26f * slow + 0.34f * peak + 0.06f * edge * tremor);
        eye = std::min(eye, -blink);
        pose.jaw_y           = -(0.10f + 0.13f * peak + 0.05f * edge * beat) * (1.0f - 0.85f * bite);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = 0.20f + 0.22f * peak + 0.07f * edge;
        pose.brow_inner      = isFemale ? (0.24f + 0.16f * peak + 0.08f * slow + 0.08f * edge)
                                        : (0.16f * slow - 0.12f * peak - 0.06f * edge);
        pose.brow_furrow     = 0.28f + 0.22f * peak + 0.08f * edge;
        pose.cheek_lift      = 0.14f + 0.16f * peak + 0.05f * edge;
        pose.nose_tension    = 0.08f + 0.12f * peak + 0.06f * edge;
        pose.lip_funnel      = 0.08f + 0.12f * moanEnv + 0.06f * edge;
        pose.lip_pucker      = 0.06f + 0.12f * bite;
        pose.lip_smile       = 0.08f * (1.0f - peak);
        pose.mouth_stretch_l = 0.12f + 0.10f * peak;
        pose.mouth_stretch_r = 0.12f + 0.10f * peak;
        pose.upper_lip_part  = (0.12f + 0.16f * peak + 0.05f * edge) * (1.0f - bite);
        pose.lower_lip_part  = (0.10f + 0.14f * peak + 0.05f * edge) * (1.0f - bite);
        pose.mouth_shape_a   = 0.08f + 0.08f * peak;
        pose.mouth_shape_b   = 0.08f + 0.08f * peak;
        pose.lip_bite        = 0.36f * bite;
        pose.lip_seal        = 0.55f * bite;
        break;
    }
    case FaceMood::Slow: {
        const float arousalK = 0.72f + 0.28f * exc01;
        const float peak     = std::clamp((0.38f * beat + 0.54f * moanEnv + 0.16f * exc01 + 0.14f * edge), 0.0f, 1.0f);
        const float biteRaw  = lipBiteWave(animT, isFemale ? 10.5f : 13.0f, (isFemale ? 2.5f : 6.0f) + ph);
        const float bite     = biteRaw * std::clamp(1.0f - moanEnv * 1.2f - 0.55f * edge, 0.0f, 1.0f) * (isKissVocal ? 0.0f : 1.0f);
        const float kissK    = isKissVocal ? vocalEnv : 0.0f;
        const float laughK   = isLaughVocal ? vocalEnv : 0.0f;

        const float baseEye  = isFemale ? 0.36f : 0.28f;
        float eye = -(baseEye * arousalK + 0.22f * slow + 0.32f * peak + 0.28f * kissK + 0.06f * edge * tremor);
        eye = std::min(eye, -blink);

        const float openMask = (1.0f - 0.85f * bite) * (1.0f - 0.85f * kissK);
        const float jawOpen  = (isFemale ? (0.11f + 0.15f * peak) : (0.07f + 0.11f * peak)) * arousalK
                             + (0.05f * edge + 0.03f * fatigue) * beat;

        pose.jaw_y           = -(jawOpen * openMask);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = (isFemale ? 0.18f : 0.16f) + 0.18f * peak + 0.14f * laughK + 0.06f * edge;
        pose.brow_inner      = isFemale ? (0.24f + 0.18f * peak + 0.08f * slow + 0.07f * edge)
                                        : (0.06f * slow - 0.10f * peak - 0.05f * edge);
        pose.brow_furrow     = (isFemale ? 0.18f : 0.24f) + 0.18f * peak + 0.06f * edge;
        pose.cheek_lift      = 0.14f + 0.14f * peak + 0.18f * laughK + 0.04f * edge;
        pose.nose_tension    = 0.05f + 0.10f * peak + 0.05f * edge;
        pose.lip_funnel      = (0.08f + 0.14f * moanEnv + 0.06f * edge) * (1.0f - bite) + 0.45f * kissK;
        pose.lip_push        = 0.34f * kissK;
        pose.lip_pucker      = 0.05f + 0.14f * bite + 0.16f * kissK;
        pose.lip_smile       = (isFemale ? 0.20f : 0.10f) * (1.0f - 0.45f * peak) + 0.22f * laughK;
        pose.mouth_stretch_l = 0.14f + 0.10f * peak + 0.14f * laughK;
        pose.mouth_stretch_r = 0.14f + 0.10f * peak + 0.14f * laughK;
        pose.upper_lip_part  = (0.14f + 0.18f * peak + 0.05f * edge) * openMask;
        pose.lower_lip_part  = (0.12f + 0.16f * peak + 0.05f * edge) * openMask;
        pose.mouth_shape_a   = (0.08f + 0.10f * peak) * openMask;
        pose.mouth_shape_b   = (0.08f + 0.08f * peak) * openMask;
        pose.lip_bite        = (isFemale ? 0.42f : 0.34f) * bite;
        pose.lip_seal        = std::clamp(0.62f * bite + 0.68f * kissK, 0.0f, 0.78f);
        break;
    }
    case FaceMood::Fast: {
        const float inten    = 0.75f + 0.20f * spdNorm + 0.10f * exc01 + 0.08f * edge;
        const float peak     = std::clamp(0.48f * beat + 0.52f * moanEnv + 0.12f * edge, 0.0f, 1.0f);
        const float bite     = lipBiteWave(animT, isFemale ? 12.0f : 11.0f, (isFemale ? 5.5f : 1.5f) + ph)
                               * std::clamp(1.0f - moanEnv * 1.4f - 0.65f * edge, 0.0f, 1.0f)
                               * (1.0f - 0.5f * beat);

        const float baseEye  = isFemale ? 0.50f : 0.40f;
        float eye = -(baseEye + 0.20f * slow + 0.34f * peak * inten + 0.06f * edge * tremor);
        eye = std::min(eye, -blink);

        const float openMask = 1.0f - 0.80f * bite;
        const float jawOpen  = (isFemale ? (0.17f + 0.18f * peak) : (0.12f + 0.14f * peak)) * inten
                             + 0.04f * edge * tremor + 0.025f * fatigue * beat;

        pose.jaw_y           = -std::clamp(jawOpen * openMask, 0.0f, 0.48f);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = std::clamp((0.24f + 0.24f * peak) * inten + 0.06f * edge, 0.0f, 0.68f);
        pose.brow_inner      = isFemale ? std::clamp((0.32f + 0.22f * peak) * inten + 0.06f * edge, -1.0f, 0.78f)
                                        : -std::clamp((0.10f + 0.16f * peak) * inten + 0.05f * edge, 0.0f, 0.48f);
        pose.brow_furrow     = std::clamp(((isFemale ? 0.28f : 0.36f) + 0.22f * peak) * inten + 0.07f * edge, 0.0f, 0.72f);
        pose.cheek_lift      = std::clamp((0.18f + 0.18f * peak) * inten, 0.0f, 0.55f);
        pose.nose_tension    = std::clamp((0.10f + 0.14f * peak) * inten + 0.06f * edge, 0.0f, 0.45f);
        pose.lip_funnel      = (0.10f + 0.18f * peak + 0.06f * edge) * openMask;
        pose.lip_pucker      = 0.06f + 0.14f * bite;
        pose.lip_smile       = isFemale ? (0.10f * (1.0f - peak)) : 0.0f;
        pose.mouth_stretch_l = (0.16f + 0.14f * peak) * inten;
        pose.mouth_stretch_r = (0.16f + 0.14f * peak) * inten;
        pose.upper_lip_part  = (0.18f + 0.22f * peak + 0.05f * edge) * openMask * inten;
        pose.lower_lip_part  = (0.16f + 0.18f * peak + 0.05f * edge) * openMask * inten;
        pose.mouth_shape_a   = (0.10f + 0.12f * peak) * openMask;
        pose.mouth_shape_b   = (0.10f + 0.10f * peak) * openMask;
        pose.lip_bite        = (isFemale ? 0.36f : 0.32f) * bite;
        pose.lip_seal        = 0.58f * bite;
        break;
    }
    case FaceMood::Climax: {
        // Multi-phase cinematic orgasm arc:
        //   Phase 1 (0.00..0.20): Onset surge — sharp intake gasp, tight squeeze, sudden brow/cheek surge.
        //   Phase 2 (0.20..0.74): Spasm peak  — stacked primary contractions (~1.95 Hz) + fine micro-tremor (~4.35 Hz)
        //                                       + optional brief ahegao eyelid-flutter windows showing rolled eyes.
        //   Phase 3 (0.74..1.00): Release/melt — tension dissolves into breathless exhale + dreamy half-smile,
        //                                        bridging seamlessly into FaceMood::Afterglow.
        float u = 0.42f;
        if (p.climaxStartMs > 0 && nowMs >= p.climaxStartMs) {
            const float durMs = std::max(1000.0f, p.climaxDurationSec * 1000.0f);
            u = std::clamp(static_cast<float>(nowMs - p.climaxStartMs) / durMs, 0.0f, 1.0f);
        }

        const float surge   = smoothstep01(u / 0.18f);
        const float release = smoothstep01((u - 0.72f) / 0.28f);
        const float peakEnv = surge * (1.0f - 0.58f * release);

        // Multi-harmonic contraction spasm (decaying smoothly through release)
        const float spasmMain  = 0.5f + 0.5f * std::sin(animT * kTau * 1.95f + ph);
        const float spasmMicro = 0.5f + 0.5f * std::sin(animT * kTau * 4.35f + ph * 2.1f);
        const float spasm      = (0.72f * spasmMain + 0.28f * spasmMicro) * (1.0f - 0.65f * release);
        const float wave       = std::clamp(peakEnv * (0.58f + 0.32f * spasm) + 0.20f * vocalEnv, 0.0f, 1.0f);

        // Eyelids: tight orgasmic squeeze, with brief half-open "ahegao" flutter windows during peak contractions
        float lidClose = 0.92f + 0.08f * wave - 0.22f * release;
        if (p.ahegaoEnabled && u > 0.18f && u < 0.85f) {
            // Brief soft flutter at spasm peaks so upward-rolled eyes are visible on close-ups
            const float flutterGate = smoothstep01((spasmMain - 0.58f) / 0.35f) * (1.0f - 0.45f * release);
            lidClose -= (isFemale ? 0.30f : 0.18f) * flutterGate;
        }
        lidClose = std::clamp(lidClose, 0.52f, 1.0f);

        // Jaw opens widest on onset/peak gasps, then softens to breathless exhale during release
        const float jawBase = isFemale ? 0.42f : 0.32f;
        const float jawPeak = (jawBase + 0.22f * wave + 0.04f * spasmMicro * peakEnv) * (1.0f - 0.35f * release);

        pose.jaw_y           = -std::clamp(jawPeak, 0.12f, 0.68f);
        pose.eye_lid         = -lidClose;
        pose.eye_squint      = std::clamp((0.38f + 0.18f * wave) * (1.0f - 0.42f * release), 0.12f, 0.60f);
        pose.brow_inner      = isFemale ? std::clamp((0.48f + 0.22f * wave) * (1.0f - 0.38f * release), 0.12f, 0.76f)
                                        : -std::clamp((0.24f + 0.16f * wave) * (1.0f - 0.55f * release), 0.0f, 0.46f);
        pose.brow_furrow     = std::clamp(((isFemale ? 0.40f : 0.48f) + 0.16f * wave) * (1.0f - 0.72f * release), 0.0f, 0.68f);
        pose.cheek_lift      = std::clamp(0.32f + 0.16f * wave - 0.06f * release, 0.16f, 0.52f);
        pose.nose_tension    = std::clamp((0.24f + 0.15f * wave) * (1.0f - 0.78f * release), 0.0f, 0.44f);
        pose.lip_funnel      = std::clamp(((isFemale ? 0.36f : 0.28f) + 0.18f * wave) * (1.0f - 0.45f * release), 0.06f, 0.62f);
        pose.lip_pucker      = (0.08f + 0.06f * wave) * (1.0f - 0.50f * release);
        pose.lip_smile       = (isFemale ? 0.22f : 0.14f) * release;  // subtle ecstatic relief smile during melt
        pose.mouth_stretch_l = std::clamp(0.24f + 0.12f * wave - 0.05f * release, 0.10f, 0.42f);
        pose.mouth_stretch_r = std::clamp(0.24f + 0.12f * wave - 0.05f * release, 0.10f, 0.42f);
        pose.upper_lip_part  = std::clamp((0.32f + 0.14f * wave) * (1.0f - 0.35f * release), 0.10f, 0.50f);
        pose.lower_lip_part  = std::clamp((0.28f + 0.12f * wave) * (1.0f - 0.35f * release), 0.08f, 0.44f);
        pose.mouth_shape_a   = (0.20f + 0.09f * wave) * (1.0f - 0.40f * release);
        pose.mouth_shape_b   = (0.18f + 0.08f * wave) * (1.0f - 0.40f * release);
        pose.lip_bite        = 0.0f;
        pose.lip_seal        = 0.0f;
        break;
    }
    case FaceMood::Afterglow: {
        // Post-orgasm blissful recovery (~7.5s): heavy dreamy lids, soft satisfied smile, slow deep recovery panting,
        // zero brow tension, gradually melting back to calm baseline.
        float agU = 0.25f;
        if (p.afterglowStartMs > 0 && nowMs >= p.afterglowStartMs) {
            const float durMs = std::max(1500.0f, p.afterglowDurationSec * 1000.0f);
            agU = std::clamp(static_cast<float>(nowMs - p.afterglowStartMs) / durMs, 0.0f, 1.0f);
        }
        const float glow = 1.0f - smoothstep01((agU - 0.48f) / 0.52f);
        const float pant = beat * (0.45f + 0.55f * glow);

        float eye = -(0.22f + 0.40f * glow + 0.12f * slow);
        eye = std::min(eye, -blink);

        pose.jaw_y           = -(0.06f + 0.12f * glow + 0.08f * pant + 0.06f * moanEnv);
        pose.eye_lid         = std::clamp(eye, -1.0f, 0.0f);
        pose.eye_squint      = 0.14f + 0.16f * glow;
        pose.brow_inner      = isFemale ? (0.18f + 0.14f * glow) : (0.06f * glow);
        pose.brow_furrow     = 0.02f * glow;
        pose.cheek_lift      = 0.16f + 0.14f * glow;
        pose.nose_tension    = 0.01f * glow;
        pose.lip_funnel      = 0.06f * pant + 0.06f * moanEnv;
        pose.lip_pucker      = 0.02f * glow;
        pose.lip_smile       = (isFemale ? 0.28f : 0.20f) * (0.55f + 0.45f * glow);
        pose.mouth_stretch_l = 0.14f + 0.08f * glow;
        pose.mouth_stretch_r = 0.14f + 0.08f * glow;
        pose.upper_lip_part  = 0.09f + 0.10f * pant;
        pose.lower_lip_part  = 0.08f + 0.09f * pant;
        pose.mouth_shape_a   = 0.06f * pant;
        pose.mouth_shape_b   = 0.05f * pant;
        pose.lip_bite        = 0.0f;
        pose.lip_seal        = 0.0f;
        break;
    }
    }

    // Subtle organic L/R asymmetry on non-oral moods (avoids robotic mirrored CGI symmetry)
    const bool isOralGiver = (mood == FaceMood::OralFemaleGiver || mood == FaceMood::OralMaleGiver);
    if (!isOralGiver) {
        const float asymAmp = (mood == FaceMood::Climax || mood == FaceMood::Afterglow) ? 0.036f : 0.024f;
        pose.mouth_stretch_l = std::clamp(pose.mouth_stretch_l + asym * asymAmp, 0.0f, 1.0f);
        pose.mouth_stretch_r = std::clamp(pose.mouth_stretch_r - asym * asymAmp, 0.0f, 1.0f);
    }

    applyExprLayer(pose, expr, mood, vocalEnv, vocalKind, blink);

    // Apply user facialIntensity scaling (preserve oral mouth geometry accuracy & full blinks)
    const float fi = std::clamp(p.intensity, 0.2f, 1.5f);
    if (std::fabs(fi - 1.0f) > 0.01f) {
        if (!isOralGiver) {
            pose.jaw_y          = std::clamp(pose.jaw_y * fi, -1.0f, 1.0f);
            pose.lip_funnel     = std::clamp(pose.lip_funnel * fi, -1.0f, 1.0f);
            pose.lip_push       = std::clamp(pose.lip_push * fi, -1.0f, 1.0f);
            pose.lip_pucker     = std::clamp(pose.lip_pucker * fi, -1.0f, 1.0f);
            pose.upper_lip_part = std::clamp(pose.upper_lip_part * fi, -1.0f, 1.0f);
            pose.lower_lip_part = std::clamp(pose.lower_lip_part * fi, -1.0f, 1.0f);
            pose.mouth_shape_a  = std::clamp(pose.mouth_shape_a * fi, -1.0f, 1.0f);
            pose.mouth_shape_b  = std::clamp(pose.mouth_shape_b * fi, -1.0f, 1.0f);
            pose.lip_bite       = std::clamp(pose.lip_bite * fi, -1.0f, 1.0f);
        }
        pose.eye_lid         = std::clamp(std::min(pose.eye_lid * fi, -blink), -1.0f, 0.0f);
        pose.eye_squint      = std::clamp(pose.eye_squint * fi, 0.0f, 1.0f);
        pose.brow_inner      = std::clamp(pose.brow_inner * fi, -1.0f, 1.0f);
        pose.brow_furrow     = std::clamp(pose.brow_furrow * fi, 0.0f, 1.0f);
        pose.cheek_lift      = std::clamp(pose.cheek_lift * fi, 0.0f, 1.0f);
        pose.nose_tension    = std::clamp(pose.nose_tension * fi, 0.0f, 1.0f);
        pose.lip_smile       = std::clamp(pose.lip_smile * fi, 0.0f, 1.0f);
        pose.mouth_stretch_l = std::clamp(pose.mouth_stretch_l * fi, 0.0f, 1.0f);
        pose.mouth_stretch_r = std::clamp(pose.mouth_stretch_r * fi, 0.0f, 1.0f);
    }
    return pose;
}

inline FacePose evaluateActorPose(const ActorFaceSlot& slot, const ActorFaceParams& p, uint64_t nowMs) {
    const float animT = (nowMs >= p.sceneStartMs)
                            ? (static_cast<float>(nowMs - p.sceneStartMs) * 0.001f)
                            : 0.0f;
    float     vocalEnv  = 0.0f;
    VocalKind vocalKind = VocalKind::None;
    evalVocalPulse(slot, nowMs, vocalEnv, vocalKind);

    const float exprT = (nowMs >= p.exprMs) ? static_cast<float>(nowMs - p.exprMs) / kExprUpdateMs : 1.0f;
    const ExprLayer expr = ExprLayer::lerp(p.exprPrev, p.exprCur, exprT);

    const FacePose target = evalMoodPose(p, p.curMood, p.curOralOpen, animT, vocalEnv, vocalKind, expr, nowMs);
    if (p.prevMood == p.curMood && std::fabs(p.prevOralOpen - p.curOralOpen) < 0.005f) {
        return target;
    }
    const float elapsedMs = (nowMs >= p.transitionMs) ? static_cast<float>(nowMs - p.transitionMs) : kStageBlendMs;
    if (elapsedMs >= kStageBlendMs) {
        return target;
    }
    const float alpha = smoothstep01(elapsedMs / kStageBlendMs);
    const FacePose prev = evalMoodPose(p, p.prevMood, p.prevOralOpen, animT, vocalEnv, vocalKind, expr, nowMs);
    return FacePose::lerp(prev, target, alpha);
}

// Binary search matching crFrame::FindDof (0x1401CFE60), sorted by (trackType, idHash).
inline const CrFrameDofEntry* findDof(const CrFrameDofEntry* entries,
                                      uint32_t numEntries,
                                      uint32_t trackType,
                                      uint32_t idHash) {
    const uint64_t key = (static_cast<uint64_t>(trackType) << 32) | static_cast<uint64_t>(idHash);
    uint32_t lo = 0;
    uint32_t hi = numEntries;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const CrFrameDofEntry& e = entries[mid];
        const uint64_t ek = (static_cast<uint64_t>(e.trackType) << 32) | static_cast<uint64_t>(e.idHash);
        if (ek < key) {
            lo = mid + 1u;
        } else if (ek > key) {
            hi = mid;
        } else {
            return &e;
        }
    }
    return nullptr;
}

inline bool isValidUserPtr(uintptr_t p) {
    return p >= 0x10000ULL && p < 0x00007FFFFFFFFFFFULL;
}

// Pure-C SEH inner writer (ZERO C++ destructors inside __try!).
inline uint32_t writeDofsToFrame(uintptr_t frameProxy,
                                 const FacePose& pose,
                                 float enableWeight,
                                 bool writeEyeGaze = false,
                                 float eyeYaw = 0.0f,
                                 float eyePitch = 0.0f) {
    const uintptr_t crFrame = *reinterpret_cast<const uintptr_t*>(frameProxy + 0x20);
    if (!isValidUserPtr(crFrame)) return 0;

    const uintptr_t dofValues = *reinterpret_cast<const uintptr_t*>(crFrame + 0x00);
    const uintptr_t desc      = *reinterpret_cast<const uintptr_t*>(crFrame + 0x08);
    if (!isValidUserPtr(dofValues) || !isValidUserPtr(desc)) return 0;

    const uintptr_t entriesPtr = *reinterpret_cast<const uintptr_t*>(desc + 0x00);
    const uint32_t  numEntries = *reinterpret_cast<const uint32_t*>(desc + 0x30);
    if (!isValidUserPtr(entriesPtr) || numEntries == 0 || numEntries > 16384u) return 0;

    const auto* entries = reinterpret_cast<const CrFrameDofEntry*>(entriesPtr);
    uint32_t written = 0;

    // 1) FaceEngine facial-layer enable weights (genericcontrol = 1.0 active / 0.0 reset)
    for (int k = 0; k < 2; ++k) {
        const CrFrameDofEntry* e = findDof(entries, numEntries, kTrackGenericControl, kFaceEnableControls[k]);
        if (e && (e->format == 4 || e->format == 3)) {
            float* dst = reinterpret_cast<float*>(dofValues + static_cast<size_t>(e->dwordOffset) * 4u);
            std::memcpy(dst, &enableWeight, sizeof(float));
        }
    }

    // 2) Jaw Vec2 (0xFFA72C3E, format 3: [0.0f, jaw_y])
    if (const CrFrameDofEntry* e = findDof(entries, numEntries, kTrackFacialTranslation, kDofJawVec2)) {
        float* dst = reinterpret_cast<float*>(dofValues + static_cast<size_t>(e->dwordOffset) * 4u);
        const float jy = std::clamp(pose.jaw_y, -1.0f, 1.0f);
        if (e->format == 3) {
            const float vec2[2] = {0.0f, jy};
            std::memcpy(dst, vec2, sizeof(vec2));
            ++written;
        } else if (e->format == 4) {
            std::memcpy(dst, &jy, sizeof(float));
            ++written;
        }
    }

    // 2b) Native Rockstar FaceEngine Eye Gaze Vec2 DOFs (0x1DD10849 Left, 0x64495675 Right, format 3: [yaw(+right), pitch(+up)])
    //     Directly drives FB_L_Eyeball / FB_R_Eyeball + natural eyelid follow inside crExpressions::ProcessAll!
    if (writeEyeGaze || enableWeight < 0.01f) {
        const float ey = (enableWeight < 0.01f) ? 0.0f : -std::clamp(eyeYaw,   -0.95f, 0.95f);
        const float ep = (enableWeight < 0.01f) ? 0.0f :  std::clamp(eyePitch, -0.85f, 0.95f);
        const float eyeVec2[2] = {ey, ep};
        const uint32_t eyeIds[2] = {kDofEyeLookL, kDofEyeLookR};
        for (int k = 0; k < 2; ++k) {
            const CrFrameDofEntry* e = findDof(entries, numEntries, kTrackFacialTranslation, eyeIds[k]);
            if (e && e->format == 3) {
                float* dst = reinterpret_cast<float*>(dofValues + static_cast<size_t>(e->dwordOffset) * 4u);
                std::memcpy(dst, eyeVec2, sizeof(eyeVec2));
                ++written;
            }
        }
    }

    // 3) All 41 unified FacialTranslation scalar DOFs (format 4)
    FacePose::DofVal scalars[41];
    pose.fillScalars(scalars);
    for (int i = 0; i < 41; ++i) {
        const CrFrameDofEntry* e = findDof(entries, numEntries, kTrackFacialTranslation, scalars[i].id);
        if (e && (e->format == 4 || e->format == 3)) {
            float* dst = reinterpret_cast<float*>(dofValues + static_cast<size_t>(e->dwordOffset) * 4u);
            const float v = std::clamp(scalars[i].val, -1.0f, 1.0f);
            std::memcpy(dst, &v, sizeof(float));
            ++written;
        }
    }
    return written;
}

inline void dispatchExprProcessAll(uintptr_t frameProxy) {
    if (!isValidUserPtr(frameProxy)) return;
    const uintptr_t skel = *reinterpret_cast<const uintptr_t*>(frameProxy + 0x08);
    if (!isValidUserPtr(skel)) return;

    const bool driverOn = g_enabled.load(std::memory_order_acquire);
    for (int i = 0; i < kMaxActors; ++i) {
        ActorFaceSlot& slot = g_slots[i];
        const uint8_t st = slot.state.load(std::memory_order_acquire);
        if (st == 0) continue;
        if (slot.skelObj.load(std::memory_order_relaxed) != skel) continue;

        if (st == 2 || !driverOn) {
            // One-frame clean neutral reset so no facial expression ever sticks after scene end!
            FacePose zeroPose{};
            writeDofsToFrame(frameProxy, zeroPose, 0.0f);
            uint8_t expected = st;
            if (slot.state.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
                slot.skelObj.store(0, std::memory_order_release);
                const int prev = g_liveSlots.fetch_sub(1, std::memory_order_acq_rel);
                if (prev <= 1) g_liveSlots.store(0, std::memory_order_release);
            }
            return;
        }

        // Lock-free seqlock snapshot of ActorFaceParams
        ActorFaceParams snap{};
        bool ok = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const uint32_t s0 = slot.seq.load(std::memory_order_acquire);
            if ((s0 & 1u) != 0u) {
                YieldProcessor();
                continue;
            }
            snap = slot.params;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (slot.seq.load(std::memory_order_acquire) == s0) {
                ok = true;
                break;
            }
        }
        if (!ok) return;

        const uint64_t nowMs = GetTickCount64();
        const FacePose pose  = evaluateActorPose(slot, snap, nowMs);
        const uint32_t dofs  = writeDofsToFrame(frameProxy, pose, 1.0f, snap.eyeGazeActive, snap.eyeYaw, snap.eyePitch);
        slot.hits.fetch_add(1, std::memory_order_relaxed);
        slot.lastDofs.store(dofs, std::memory_order_relaxed);
        return;
    }
}

// Entry point invoked from hook_stub::expr_hook before crExpressions::ProcessAll (0x0011B580).
inline void onExprProcessAll(uintptr_t frameProxy) {
    if (g_liveSlots.load(std::memory_order_relaxed) <= 0 || diag::off(diag::kFace)) return;
    if (g_faults.load(std::memory_order_relaxed) >= 8u) return;
    __try {
        dispatchExprProcessAll(frameProxy);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faults.fetch_add(1, std::memory_order_relaxed);
    }
}

// ============================================================================
//  Script-Thread Control API (called from OStimGTA.cpp / FacialEngine)
// ============================================================================
inline void setEnabled(bool enabled) {
    const bool prev = g_enabled.exchange(enabled, std::memory_order_acq_rel);
    if (prev && !enabled) {
        for (int i = 0; i < kMaxActors; ++i) {
            uint8_t exp = 1;
            g_slots[i].state.compare_exchange_strong(exp, 2, std::memory_order_acq_rel);
        }
    }
}

inline void updateActor(int actorIdx,
                        uintptr_t skelObj,
                        bool isFemale,
                        FaceMood mood,
                        float oralOpen,
                        float excitement01,
                        float speed,
                        float intensity,
                        const ExprLayer* expr = nullptr,
                        uint64_t climaxStartMs = 0,
                        float climaxDurationSec = 5.0f,
                        uint64_t afterglowStartMs = 0,
                        float afterglowDurationSec = 7.5f,
                        float stamina01 = 1.0f,
                        bool ahegaoEnabled = true,
                        float eyeYaw = 0.0f,
                        float eyePitch = 0.0f,
                        bool eyeGazeActive = false) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return;
    ActorFaceSlot& slot = g_slots[actorIdx];

    if (!isValidUserPtr(skelObj)) {
        uint8_t exp = 1;
        slot.state.compare_exchange_strong(exp, 2, std::memory_order_acq_rel);
        return;
    }

    const uint64_t nowMs = GetTickCount64();
    const uint8_t  curSt = slot.state.load(std::memory_order_acquire);
    const bool     wasActive = (curSt == 1);

    const uint32_t s = slot.seq.load(std::memory_order_relaxed);
    slot.seq.store(s + 1u, std::memory_order_release);

    ActorFaceParams& p = slot.params;
    p.isFemale             = isFemale;
    p.excitement01         = std::clamp(excitement01, 0.0f, 1.0f);
    p.speed                = std::clamp(speed, 0.4f, 2.5f);
    p.intensity            = std::clamp(intensity, 0.2f, 1.5f);
    p.phaseOffset          = static_cast<float>(actorIdx) * 1.37f;
    p.climaxStartMs        = climaxStartMs;
    p.climaxDurationSec    = std::clamp(climaxDurationSec, 1.0f, 20.0f);
    p.afterglowStartMs     = afterglowStartMs;
    p.afterglowDurationSec = std::clamp(afterglowDurationSec, 1.5f, 20.0f);
    p.stamina01            = std::clamp(stamina01, 0.0f, 1.0f);
    p.ahegaoEnabled        = ahegaoEnabled;
    p.eyeYaw               = std::clamp(eyeYaw, -1.0f, 1.0f);
    p.eyePitch             = std::clamp(eyePitch, -1.0f, 1.0f);
    p.eyeGazeActive        = eyeGazeActive;

    const ExprLayer newExpr = expr ? *expr : ExprLayer{};
    const float exprT = (nowMs >= p.exprMs) ? static_cast<float>(nowMs - p.exprMs) / kExprUpdateMs : 1.0f;
    p.exprPrev = wasActive ? ExprLayer::lerp(p.exprPrev, p.exprCur, exprT) : newExpr;
    p.exprCur  = newExpr;
    p.exprMs   = nowMs;

    const float clampedOral = std::clamp(oralOpen, 0.0f, 1.25f);
    if (!wasActive) {
        p.curMood      = mood;
        p.prevMood     = mood;
        p.curOralOpen  = clampedOral;
        p.prevOralOpen = clampedOral;
        p.transitionMs = nowMs;
        p.sceneStartMs = nowMs;
    } else if (p.curMood != mood || std::fabs(p.curOralOpen - clampedOral) >= 0.02f) {
        p.prevMood     = p.curMood;
        p.prevOralOpen = p.curOralOpen;
        p.curMood      = mood;
        p.curOralOpen  = clampedOral;
        p.transitionMs = nowMs;
    }

    slot.seq.store(s + 2u, std::memory_order_release);
    slot.skelObj.store(skelObj, std::memory_order_release);

    const uint8_t prevSt = slot.state.exchange(1, std::memory_order_acq_rel);
    if (prevSt == 0) {
        g_liveSlots.fetch_add(1, std::memory_order_acq_rel);
    }
}

inline void updateActorSkelPtr(int actorIdx, uintptr_t skelObj) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return;
    if (g_slots[actorIdx].state.load(std::memory_order_acquire) == 1 && isValidUserPtr(skelObj)) {
        g_slots[actorIdx].skelObj.store(skelObj, std::memory_order_release);
    }
}

inline void onVocalTrigger(int actorIdx, VocalKind kind) {
    if (actorIdx < 0 || actorIdx >= kMaxActors || kind == VocalKind::None) return;
    ActorFaceSlot& slot = g_slots[actorIdx];
    slot.vocalKind.store(static_cast<uint8_t>(kind), std::memory_order_relaxed);
    slot.vocalStartMs.store(GetTickCount64(), std::memory_order_release);
}

inline void clearActor(int actorIdx) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return;
    ActorFaceSlot& slot = g_slots[actorIdx];
    uint8_t exp = 1;
    slot.state.compare_exchange_strong(exp, 2, std::memory_order_acq_rel);
    slot.vocalStartMs.store(0, std::memory_order_release);
    slot.vocalKind.store(0, std::memory_order_relaxed);
}

inline void clearAll() {
    for (int i = 0; i < kMaxActors; ++i) {
        clearActor(i);
    }
}

inline void resetHardForUnload() {
    g_enabled.store(false, std::memory_order_release);
    g_liveSlots.store(0, std::memory_order_release);
    for (int i = 0; i < kMaxActors; ++i) {
        g_slots[i].state.store(0, std::memory_order_release);
        g_slots[i].skelObj.store(0, std::memory_order_release);
        g_slots[i].vocalStartMs.store(0, std::memory_order_release);
        g_slots[i].vocalKind.store(0, std::memory_order_relaxed);
    }
}

}  // namespace face_driver

struct FacialPoseOut {
    float jawOpen       = 0.0f;
    float oralJawExtra  = 0.0f;  // 0..1 additive FB_Jaw opening boost for OralFemaleGiver on top of FaceEngine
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
    // When nativeFaceDriverActive is true, Rockstar's FaceEngine (crExpressions::ProcessAll) drives all 44 facial DOFs
    // directly, so coarse SET_PLAYER_FACIAL_MOOD and bone-hack jaw/lid/brow overrides are suppressed while keeping Gaze & Tongue!
    FacialPoseOut updateActor(Ped ped,
                              float dt,
                              const std::string& overrideExpr,
                              const std::string& eventExpr,
                              float eventDur,
                              float excitement,
                              float normSpeed,
                              float lookPitch,
                              float lookYaw,
                              bool useNativeMood,
                              bool nativeFaceDriverActive = false,
                              float targetOralJawExtra = 0.0f,
                              const face_driver::ExprLayer* expr = nullptr,
                              bool isFemale = true,
                              bool climaxAhegao = true,
                              float stamina01 = 1.0f,
                              float climaxProgress01 = -1.0f) {
        FacialPoseOut out{};
        if (!ped.valid()) return out;

        const float clampedDt = std::clamp(dt, 0.0005f, 0.12f);
        const float exc01     = std::clamp(excitement * 0.01f, 0.0f, 1.0f);
        const float spd01     = std::clamp(normSpeed, 0.0f, 1.0f);
        const float fatigue   = 1.0f - std::clamp(stamina01, 0.0f, 1.0f);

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

        if (expr) {
            const bool sceneGaze   = std::fabs(clampedLookPitch) > 0.02f || std::fabs(clampedLookYaw) > 0.02f;
            const bool eventActive = !st.activeEventExpr.empty() && st.eventRemaining > 0.0f;
            applyExprToPreset(chosen, *expr, isOralBias, eventActive, sceneGaze);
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

        // Blend Layer 3 gaze with expression eye bias.
        // When an explicit look / Auto-Eye Contact target is active, keep full gaze accuracy (1.0)
        // instead of letting arousal half-lids attenuate eye tracking 25-50% short of the partner's eyes.
        const bool hasDirectGaze = (std::fabs(clampedLookPitch) > 0.005f || std::fabs(clampedLookYaw) > 0.005f);
        const float gw = hasDirectGaze
                             ? 1.0f
                             : std::clamp(chosen.gazeWeight * (1.0f - tgtBlink * 0.65f), 0.0f, 1.0f);
        float tgtEyePitch = std::clamp(chosen.eyePitch * (1.0f - gw) + clampedLookPitch * gw, -1.0f, 1.0f);
        float tgtEyeYaw   = std::clamp(chosen.eyeYaw * (1.0f - gw) + clampedLookYaw * gw, -1.0f, 1.0f);
        if (isOralBias && std::fabs(clampedLookPitch) < 0.02f) {
            tgtEyePitch = std::clamp(tgtEyePitch + 0.18f, -1.0f, 1.0f);
        }

        // Climax eye-roll / subtle ahegao tongue peek (peaks during phase 2, melts during phase 3)
        if (climaxAhegao && climaxProgress01 >= 0.0f && climaxProgress01 <= 1.0f) {
            const float surge   = face_driver::smoothstep01(climaxProgress01 / 0.18f);
            const float release = face_driver::smoothstep01((climaxProgress01 - 0.72f) / 0.28f);
            const float peakK   = surge * (1.0f - release);
            const float rollUp  = (isFemale ? 0.86f : 0.62f) * peakK;
            tgtEyePitch = std::clamp(std::max(tgtEyePitch, rollUp), -1.0f, 1.0f);
            tgtEyeYaw  *= (1.0f - 0.75f * peakK);  // center eyes gently during upward roll
            if (isFemale && !isOralBias && peakK > 0.25f) {
                tgtTongue = std::max(tgtTongue, 0.34f * peakK);
            }
        }

        // ---- Procedural breathing micro-motion (frequency & depth scale with excitement, speed & fatigue) ----
        const float breathHz = 0.28f + 0.32f * exc01 + 0.22f * spd01 + 0.16f * fatigue;
        st.breathPhase += clampedDt * breathHz * 6.2831853f;
        if (st.breathPhase > 628.31853f) st.breathPhase -= 628.31853f;
        const float breathWave = std::sin(st.breathPhase);
        const float breathAmp  = 0.025f + 0.065f * exc01 + 0.035f * spd01 + 0.035f * fatigue;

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

        const float tgtOralJaw = std::clamp(targetOralJawExtra, 0.0f, 1.0f);
        st.current.jawOpen      += (tgtJaw      - st.current.jawOpen)      * jawAlpha;
        st.current.oralJawExtra += (tgtOralJaw  - st.current.oralJawExtra) * jawAlpha;
        st.current.eyePitch     += (tgtEyePitch - st.current.eyePitch)     * eyeAlpha;
        st.current.eyeYaw    += (tgtEyeYaw   - st.current.eyeYaw)    * eyeAlpha;
        st.current.blink     += (tgtBlink    - st.current.blink)     * blinkAlpha;
        st.current.brow      += (tgtBrow     - st.current.brow)      * browAlpha;
        st.current.tongueOut += (tgtTongue   - st.current.tongueOut) * tongueAlpha;

        // ---- GTA VI native facial mood override (fallback ONLY when FaceEngine DOF hook is inactive) ----
        const bool applyLegacyNativeMood = useNativeMood && !nativeFaceDriverActive;
        if (applyLegacyNativeMood) {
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
            st.current.moodDrivesJaw = nativeFaceDriverActive;
        }

        FacialPoseOut res = st.current;
        if (nativeFaceDriverActive) {
            // Native FaceEngine drives eyelids, brows, jaw, cheeks & lips via 44 DOFs;
            // keep ONLY eyeball gaze (eyePitch/eyeYaw) and tongueOut in SkeletonEngine.
            res.jawOpen       = 0.0f;
            res.blink         = 0.0f;
            res.brow          = 0.0f;
            res.moodDrivesJaw = true;
        }
        return res;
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

    void onVocalTrigger(int actorIdx, face_driver::VocalKind kind) {
        face_driver::onVocalTrigger(actorIdx, kind);
    }

    void clearAll() {
        face_driver::clearAll();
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

    // JSON expression layer -> coarse bone preset (eyes/tongue always; jaw/lids/brow only matter without the DOF hook).
    static void applyExprToPreset(Preset& c, const face_driver::ExprLayer& e, bool isOral, bool eventActive, bool sceneGaze) {
        auto mix = [](float a, float b, float w) { return a + (b - a) * std::clamp(w, 0.0f, 1.0f); };
        const float wBall = e.wBall * (sceneGaze ? e.ballBeatsGaze : 1.0f);  // scene gaze outranks the underlying layer
        c.eyePitch   = mix(c.eyePitch,   e.eyePitch, wBall);
        c.eyeYaw     = mix(c.eyeYaw,     e.eyeYaw,   wBall);
        c.gazeWeight = mix(c.gazeWeight, 0.15f,      wBall);
        c.tongueOut  = std::max(c.tongueOut, e.tongueOut);
        if (!isOral) {
            const float jaw = mix(c.jawOpen, -e.pose.jaw_y, e.wMouth * face_driver::kExprBlend);
            c.jawOpen = eventActive ? std::max(c.jawOpen, jaw) : jaw;
        }
        c.blink = mix(c.blink, -e.pose.eye_lid,   e.wLid  * face_driver::kExprBlend);
        c.brow  = mix(c.brow,  e.pose.brow_inner, e.wBrow * face_driver::kExprBlend);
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
            return {0.92f, 0.34f, 0.0f, 0.54f, 0.22f, 0.0f, 0.20f, kMoodPanic};
        }
        if (n == "afterglow") {
            // Post-orgasm dreamy recovery — heavy relaxed lids, gentle parted lips, soft happy warmth.
            return {0.22f, 0.06f, 0.0f, 0.44f, 0.16f, 0.0f, 0.55f, kMoodTired};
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
