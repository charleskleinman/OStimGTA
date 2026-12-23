// src/ppa_engine.h — Procedural Penis Animations (PPA) for OStimGTA.
//
// Inspired by Skyrim OStim's PPA (Procedural Penis Animations):
//   - Real-time 3D spring-damper inertia + relative gravity on male anatomy
//   - Smooth arousal-driven erection ramp & post-orgasm softening
//   - Live penetration depth (0..1) and axial thrust velocity tracking
//   - Multi-segment progressive spline flex across MH_C_PenisBase..MH_C_PenisTip
//   - Traveling base->tip climax arterial throb + scrotum contraction pulse
//   - Lock-free thrust-impact impulse handoff to partner's body_physics.h
//
// Strict Pose-Thread Contract:
//   - Zero heap allocations, zero mutexes, zero thread_local, zero game natives.
//   - Pure scalar math over fixed-size kMaxActors arrays + atomics.
//   - Standalone unit-testable (no Windows-only types required).
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace ostim::ppa {

static constexpr int   kMaxActors = 8;
static constexpr int   kBoneCount = 6;
static constexpr float kPi        = 3.14159265358979323846f;
static constexpr float kTau       = 6.28318530717958647692f;
static constexpr float kDegToRad  = kPi / 180.0f;

// Runtime settings (written on scriptMain, read lock-free on pose thread)
inline std::atomic<bool>  g_enabled{true};
inline std::atomic<float> g_strength{1.0f};  // 0.0..2.0
inline std::atomic<bool>  g_frozen{false};   // PhotoMode Freeze-Frame hold

// Lock-free thrust-impact impulse channel: PPA (male actor) writes upward/forward jolt impulse
// into the receiving partner's slot; body_physics.h atomically consumes & clears it on the receiver's tick.
inline std::atomic<float> g_thrustImpulse[kMaxActors] = {};

inline void publishThrustImpulse(int targetActorIdx, float magnitude) {
    if (targetActorIdx < 0 || targetActorIdx >= kMaxActors) return;
    if (!std::isfinite(magnitude) || magnitude <= 0.001f) return;
    const float clamped = std::clamp(magnitude, 0.0f, 1.5f);
    float cur = g_thrustImpulse[targetActorIdx].load(std::memory_order_relaxed);
    while (clamped > cur &&
           !g_thrustImpulse[targetActorIdx].compare_exchange_weak(
               cur, clamped, std::memory_order_release, std::memory_order_relaxed)) {
    }
}

inline float consumeThrustImpulse(int actorIdx) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return 0.0f;
    const float v = g_thrustImpulse[actorIdx].exchange(0.0f, std::memory_order_acq_rel);
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.5f) : 0.0f;
}

inline float smoothstep01(float x) {
    const float u = std::clamp(x, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

// Lock-free MH_C_PenisTip world-space telemetry published from skeleton_engine.h pose hook
// and consumed by physiology_engine.h on scriptMain fiber for OCum PTFX jet alignment & arterial throb sync.
struct PenisTipTelemetry {
    float   tipPos[3]     = {0.0f, 0.0f, 0.0f};
    float   tipDir[3]     = {0.0f, 1.0f, 0.0f};
    float   climaxThrob   = 0.0f;
    float   erectFactor   = 0.0f;
    float   depth01       = 0.0f;
    int     partnerIdx    = -1;
    bool    isPenetrating = false;
    bool    valid         = false;
    double  timestampSec  = 0.0;
};

struct PenisTipSlot {
    std::atomic<uint32_t> seq{0};
    PenisTipTelemetry     data{};
};

inline PenisTipSlot g_penisTip[kMaxActors] = {};

inline void publishPenisTip(int actorIdx, const PenisTipTelemetry& t) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return;
    PenisTipSlot& slot = g_penisTip[actorIdx];
    const uint32_t s = slot.seq.load(std::memory_order_relaxed);
    slot.seq.store(s + 1u, std::memory_order_release);  // odd = write in progress
    slot.data = t;
    slot.seq.store(s + 2u, std::memory_order_release);  // even = consistent snapshot
}

inline bool readPenisTip(int actorIdx, PenisTipTelemetry& out) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return false;
    const PenisTipSlot& slot = g_penisTip[actorIdx];
    for (int tries = 0; tries < 4; ++tries) {
        const uint32_t s1 = slot.seq.load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        const PenisTipTelemetry copy = slot.data;
        const uint32_t s2 = slot.seq.load(std::memory_order_acquire);
        if (s1 == s2) {
            out = copy;
            return copy.valid;
        }
    }
    return false;
}

inline void clearPenisTip(int actorIdx) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return;
    PenisTipTelemetry empty{};
    publishPenisTip(actorIdx, empty);
}

// Per-frame inputs gathered by skeleton_engine.h (all pure POD floats/bools)
struct PpaInput {
    uintptr_t skelObj          = 0;
    double    nowSec           = 0.0;
    int       sosBend          = 0;      // -10 (flaccid) .. +9
    float     basePitchDeg     = 5.0f;   // base pitch from sosBend
    float     aimPitchDeltaDeg = 0.0f;   // closed-form oral/penetration/handjob pitch delta
    float     aimYawRad        = 0.0f;   // closed-form yaw
    float     aimLenBoost      = 1.0f;   // 1.0..1.12
    float     shaftLen         = 0.17f;  // effective shaft length (m)
    float     excitement01     = 0.0f;   // 0..1
    bool      isClimaxing      = false;
    bool      isAfterglow      = false;
    bool      isEngaged        = false;  // true if oral/vaginal/anal/handjob active
    bool      isPenetrating    = false;  // true if vaginal/anal/oral contact depth valid
    int       partnerActorIdx  = -1;     // receiver actor index for thrust-impact coupling
    float     partnerDist      = 1.0f;   // base-to-opening distance (m) when isPenetrating
    float     baseWorldPos[3]  = {0.0f, 0.0f, 0.0f};
    bool      hasBaseWorldPos  = false;
    // Parent bone world orientation quaternion (x,y,z,w); parent local axes: +X down, +Y forward, +Z right
    float     parentWorldQ[4]  = {0.0f, 0.0f, 0.0f, 1.0f};
    bool      hasParentWorldQ  = false;
};

// Output procedural modifiers applied to the 6-bone genital chain + scrotum
struct PpaOutput {
    float erectFactor            = 1.0f;                  // 0 (flaccid) .. 1 (full erect)
    float segPitchRad[kBoneCount] = {};                   // per-segment local Z pitch (radians)
    float segYawRad[kBoneCount]   = {};                   // per-segment local Y yaw (radians)
    float segLenMult[kBoneCount]  = {1, 1, 1, 1, 1, 1};   // per-segment translation length multiplier
    float girthScale[3]          = {1.0f, 1.0f, 1.0f};    // MH_C_Penis01 scale (x,y,z)
    float scrotumLiftX           = 0.0f;                  // negative X lifts scrotum up during climax contraction
    float scrotumFwdY            = 0.0f;                  // positive Y tucks forward
    float depth01                = 0.0f;                  // live 0..1 penetration depth
    float thrustVel              = 0.0f;                  // live smoothed axial thrust rate (/s)
    float climaxThrob            = 0.0f;                  // 0..1 current climax arterial pulse
};

struct PpaActorState {
    uintptr_t skelObj         = 0;
    double    lastSec         = 0.0;
    double    climaxStartSec  = 0.0;
    bool      wasClimaxing    = false;

    float     erectCur        = 1.0f;

    // 2D angular spring-damper (pitch deg, yaw rad) driven by pelvis acceleration + gravity
    float     pitchOffDeg     = 0.0f;
    float     pitchVelDeg     = 0.0f;
    float     yawOffRad       = 0.0f;
    float     yawVelRad       = 0.0f;

    // Pelvis/base world velocity tracking for inertia
    bool      hasPrevPos      = false;
    float     prevPos[3]      = {0.0f, 0.0f, 0.0f};
    float     prevVel[3]      = {0.0f, 0.0f, 0.0f};

    // Penetration depth & thrust tracking
    float     depthSmooth     = 0.0f;
    float     prevDepth       = 0.0f;
    float     thrustVelSmooth = 0.0f;
    float     prevThrustVel   = 0.0f;
    float     impactCooldown  = 0.0f;

    void reset(uintptr_t skel, double nowSec, float initErect) {
        skelObj         = skel;
        lastSec         = nowSec;
        climaxStartSec  = 0.0;
        wasClimaxing    = false;
        erectCur        = initErect;
        pitchOffDeg     = 0.0f;
        pitchVelDeg     = 0.0f;
        yawOffRad       = 0.0f;
        yawVelRad       = 0.0f;
        hasPrevPos      = false;
        prevPos[0] = prevPos[1] = prevPos[2] = 0.0f;
        prevVel[0] = prevVel[1] = prevVel[2] = 0.0f;
        depthSmooth     = 0.0f;
        prevDepth       = 0.0f;
        thrustVelSmooth = 0.0f;
        prevThrustVel   = 0.0f;
        impactCooldown  = 0.0f;
    }
};

inline PpaActorState g_states[kMaxActors] = {};

inline void resetActor(int actorIdx) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return;
    g_states[actorIdx].reset(0, 0.0, 1.0f);
    g_thrustImpulse[actorIdx].store(0.0f, std::memory_order_relaxed);
    clearPenisTip(actorIdx);
}

inline void resetAll() {
    for (int i = 0; i < kMaxActors; ++i) {
        resetActor(i);
    }
}

// Rotates vector v by conjugate of unit quaternion q (world -> parent local)
inline void rotateByConjQ(const float q[4], const float v[3], float out[3]) {
    const float qx = -q[0], qy = -q[1], qz = -q[2], qw = q[3];
    const float tx = 2.0f * (qy * v[2] - qz * v[1]);
    const float ty = 2.0f * (qz * v[0] - qx * v[2]);
    const float tz = 2.0f * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * tx + (qy * tz - qz * ty);
    out[1] = v[1] + qw * ty + (qz * tx - qx * tz);
    out[2] = v[2] + qw * tz + (qx * ty - qy * tx);
}

// Core pure-math step function (explicitly decoupled so unit tests can drive PpaActorState directly!)
inline PpaOutput stepActor(PpaActorState& st,
                           const PpaInput& in,
                           bool ppaEnabled,
                           float ppaStrength,
                           int* outImpactPartnerIdx = nullptr,
                           float* outImpactMagnitude = nullptr) {
    if (outImpactPartnerIdx) *outImpactPartnerIdx = -1;
    if (outImpactMagnitude)  *outImpactMagnitude  = 0.0f;

    // Baseline static GTA VI erection constants (identical to skeleton_engine.h kErect* tuning)
    static constexpr float kBaseBendFrac[4]   = {0.85f, 0.07f, 0.05f, 0.03f};
    static constexpr float kErectLenMult      = 1.50f;
    static constexpr float kErectGirth[3]     = {1.12f, 1.15f, 1.15f};

    PpaOutput out{};
    const float strength = ppaEnabled ? std::clamp(ppaStrength, 0.0f, 2.0f) : 0.0f;
    const bool  flaccidCmd = (in.sosBend <= -10);

    // 1. Target arousal-driven erection (1.0 when engaged or aroused; smooth ramp in idle; mild softening in afterglow)
    float targetErect = 0.0f;
    if (!flaccidCmd) {
        if (!ppaEnabled || in.isEngaged || in.isPenetrating || in.isClimaxing) {
            targetErect = 1.0f;
        } else if (in.isAfterglow) {
            targetErect = 0.80f;
        } else {
            // Smooth arousal buildup in idle/foreplay (never shrinks too small; builds naturally 0.58 -> 1.0)
            targetErect = 0.58f + 0.42f * smoothstep01((in.excitement01 - 0.04f) / 0.34f);
        }
    }

    if (st.skelObj != in.skelObj || in.nowSec < st.lastSec) {
        st.reset(in.skelObj, in.nowSec, targetErect);
    }

    const bool   frozen = g_frozen.load(std::memory_order_relaxed);
    const double rawDt  = in.nowSec - st.lastSec;
    const float  dt     = (!frozen && rawDt > 0.0 && rawDt <= 0.10) ? static_cast<float>(rawDt) : 0.0f;
    st.lastSec = in.nowSec;

    // Smooth erection follow
    if (dt > 1e-4f && ppaEnabled) {
        const float tau = (targetErect >= st.erectCur) ? 0.55f : 1.15f;
        const float alpha = 1.0f - std::exp(-dt / tau);
        st.erectCur += (targetErect - st.erectCur) * alpha;
    } else if (!ppaEnabled) {
        st.erectCur = targetErect;
    }
    st.erectCur = std::clamp(st.erectCur, 0.0f, 1.0f);
    out.erectFactor = st.erectCur;

    if (st.erectCur <= 0.002f) {
        // Fully flaccid
        st.pitchOffDeg = st.pitchVelDeg = 0.0f;
        st.yawOffRad   = st.yawVelRad   = 0.0f;
        st.depthSmooth = st.thrustVelSmooth = 0.0f;
        return out;
    }

    // 2. Climax onset & traveling arterial throb envelope
    if (in.isClimaxing && !st.wasClimaxing) {
        st.climaxStartSec = in.nowSec;
    }
    st.wasClimaxing = in.isClimaxing;

    float climaxAge   = 0.0f;
    float climaxPulse = 0.0f;
    if (in.isClimaxing && ppaEnabled && strength > 0.01f) {
        climaxAge = static_cast<float>(std::max(0.0, in.nowSec - st.climaxStartSec));
        // Decaying pulse train (~1.95 Hz contractions, sharpest in first 3.5s)
        const float decay = std::exp(-climaxAge * 0.24f);
        const float rawWave = 0.5f + 0.5f * std::sin(climaxAge * kTau * 1.95f - kPi * 0.5f);
        // Sharpen pulse peaks (pow 1.6) so contractions read like genuine arterial throbs
        climaxPulse = std::pow(std::clamp(rawWave, 0.0f, 1.0f), 1.6f) * decay * std::min(strength, 1.5f);
    }
    out.climaxThrob = climaxPulse;

    // 3. Penetration depth & axial thrust velocity tracking
    float rawDepth = 0.0f;
    if (in.isPenetrating && in.shaftLen > 0.04f && std::isfinite(in.partnerDist)) {
        const float effLen = std::clamp(in.shaftLen, 0.06f, 0.35f);
        rawDepth = std::clamp(1.0f - (in.partnerDist / (effLen * 1.05f)), 0.0f, 1.0f);
    }

    if (dt > 1e-4f) {
        if (st.impactCooldown > 0.0f) st.impactCooldown = std::max(0.0f, st.impactCooldown - dt);

        const float dAlpha = 1.0f - std::exp(-dt / 0.045f);
        st.prevDepth = st.depthSmooth;
        st.depthSmooth += (rawDepth - st.depthSmooth) * dAlpha;

        const float instVel = std::clamp((st.depthSmooth - st.prevDepth) / dt, -8.0f, 8.0f);
        const float vAlpha  = 1.0f - std::exp(-dt / 0.055f);
        st.prevThrustVel = st.thrustVelSmooth;
        st.thrustVelSmooth += (instVel - st.thrustVelSmooth) * vAlpha;

        // Detect deep thrust bottom-out (high depth + rapid inward velocity decelerating)
        if (ppaEnabled && strength > 0.05f && in.isPenetrating && in.partnerActorIdx >= 0 &&
            st.impactCooldown <= 0.0f && st.depthSmooth >= 0.58f &&
            st.prevThrustVel > 0.55f && st.thrustVelSmooth < st.prevThrustVel - 0.20f) {
            const float mag = std::clamp((st.prevThrustVel - 0.35f) * 0.42f * strength, 0.12f, 1.25f);
            st.impactCooldown = 0.20f;
            if (outImpactPartnerIdx) *outImpactPartnerIdx = in.partnerActorIdx;
            if (outImpactMagnitude)  *outImpactMagnitude  = mag;
        }
    }
    out.depth01   = st.depthSmooth;
    out.thrustVel = st.thrustVelSmooth;

    // 4. Real-time 3D Spring-Damper Inertia + Gravity Sag
    if (dt > 1e-4f && ppaEnabled && strength > 0.01f && in.hasBaseWorldPos && in.hasParentWorldQ) {
        float accW[3] = {0.0f, 0.0f, 0.0f};
        if (st.hasPrevPos) {
            const float vx = (in.baseWorldPos[0] - st.prevPos[0]) / dt;
            const float vy = (in.baseWorldPos[1] - st.prevPos[1]) / dt;
            const float vz = (in.baseWorldPos[2] - st.prevPos[2]) / dt;
            if (std::isfinite(vx + vy + vz)) {
                const float speedSq = vx * vx + vy * vy + vz * vz;
                // Teleport / cut guard (> 6 m/s means scene teleport -> reset velocity)
                if (speedSq < 36.0f) {
                    accW[0] = std::clamp((vx - st.prevVel[0]) / dt, -35.0f, 35.0f);
                    accW[1] = std::clamp((vy - st.prevVel[1]) / dt, -35.0f, 35.0f);
                    accW[2] = std::clamp((vz - st.prevVel[2]) / dt, -35.0f, 35.0f);
                    st.prevVel[0] = vx;
                    st.prevVel[1] = vy;
                    st.prevVel[2] = vz;
                } else {
                    st.prevVel[0] = st.prevVel[1] = st.prevVel[2] = 0.0f;
                }
            }
        }
        st.prevPos[0] = in.baseWorldPos[0];
        st.prevPos[1] = in.baseWorldPos[1];
        st.prevPos[2] = in.baseWorldPos[2];
        st.hasPrevPos = true;

        // Effective force in world space: gravity (0, 0, -9.81) minus base acceleration
        const float forceW[3] = {-accW[0], -accW[1], -9.81f - accW[2]};
        float forceLoc[3] = {};
        rotateByConjQ(in.parentWorldQ, forceW, forceLoc);
        // Parent local axes: +X down, +Y forward, +Z right
        // Positive force along +X (down) bends pitch downward (-pitch); +Z (right) bends yaw right (-yaw)
        // Subtract baseline standing gravity (+9.81 along +X) so standing rest stays near authored sosBend,
        // while supine/prone/doggy postures feel subtle realistic relative gravity!
        const float relDownX  = forceLoc[0] - 9.81f;
        const float relRightZ = forceLoc[2];

        // Stiffen spring smoothly when engaged/penetrating so shaft never clips outside partner opening
        const float engageLock = std::clamp(
            (in.isPenetrating ? (0.55f + 0.45f * st.depthSmooth) : (in.isEngaged ? 0.50f : 0.0f)),
            0.0f, 1.0f);
        const float freeGain   = (1.0f - 0.72f * engageLock) * strength;
        const float stiffness  = 140.0f + 190.0f * engageLock;
        const float damping    = 14.5f  + 13.5f  * engageLock;

        // Target rest offset from relative gravity + slight inertial lag
        const float drivePitch = -relDownX  * 0.55f * freeGain;  // deg/s^2 equivalent force scaled
        const float driveYaw   = -relRightZ * 0.0085f * freeGain;

        // Semi-implicit Euler with sub-stepping for rock-solid stability at any FPS (30..240 Hz)
        const int subSteps = (dt > 0.020f) ? 2 : 1;
        const float h = dt / static_cast<float>(subSteps);
        for (int s = 0; s < subSteps; ++s) {
            const float aPitch = drivePitch * 18.0f - stiffness * st.pitchOffDeg - damping * st.pitchVelDeg;
            st.pitchVelDeg += aPitch * h;
            st.pitchOffDeg += st.pitchVelDeg * h;

            const float aYaw = driveYaw * 18.0f - stiffness * st.yawOffRad - damping * st.yawVelRad;
            st.yawVelRad += aYaw * h;
            st.yawOffRad += st.yawVelRad * h;
        }

        const float maxPitchOff = (11.0f - 7.5f * engageLock) * std::min(strength, 1.5f);
        const float maxYawOff   = (0.15f - 0.10f * engageLock) * std::min(strength, 1.5f);
        st.pitchOffDeg = std::clamp(st.pitchOffDeg, -maxPitchOff, maxPitchOff);
        st.yawOffRad   = std::clamp(st.yawOffRad,   -maxYawOff,   maxYawOff);
    } else if (!ppaEnabled || strength <= 0.01f) {
        st.pitchOffDeg = st.pitchVelDeg = 0.0f;
        st.yawOffRad   = st.yawVelRad   = 0.0f;
    }

    // 5. Assemble multi-segment progressive bend + climax throb + thrust flex
    const float climaxTwitchDeg = 4.8f * climaxPulse;
    // Arousal/erection droop: partial erection droops smoothly downward toward flaccid hang
    const float erectDroopDeg   = (1.0f - st.erectCur) * -42.0f;
    const float totalPitchDeg   = std::clamp(
        in.basePitchDeg + in.aimPitchDeltaDeg + st.pitchOffDeg * 0.65f + climaxTwitchDeg + erectDroopDeg,
        -80.0f, 90.0f);

    // Thrust axial drag adds subtle organic curve along mid-shaft during fast strokes
    const float thrustFlexDeg   = ppaEnabled
                                      ? std::clamp(st.thrustVelSmooth * 1.15f * strength * (1.0f - 0.5f * st.depthSmooth),
                                                   -4.5f, 4.5f)
                                      : 0.0f;
    // Dynamic spring flex distributes extra whip/lag progressively into mid/tip segments
    const float dynamicTipDeg   = ppaEnabled ? (st.pitchOffDeg * 0.35f + thrustFlexDeg) : 0.0f;

    // Natural anatomical upward curvature along shaft (stronger when fully erect)
    const float naturalArchDeg  = ppaEnabled ? (2.8f * st.erectCur * std::min(strength, 1.3f)) : 0.0f;

    out.segPitchRad[0] = (90.0f + kBaseBendFrac[0] * totalPitchDeg) * kDegToRad;
    out.segPitchRad[1] = (kBaseBendFrac[1] * totalPitchDeg + 0.30f * dynamicTipDeg + 0.35f * naturalArchDeg) * kDegToRad;
    out.segPitchRad[2] = (kBaseBendFrac[2] * totalPitchDeg + 0.38f * dynamicTipDeg + 0.40f * naturalArchDeg) * kDegToRad;
    out.segPitchRad[3] = (kBaseBendFrac[3] * totalPitchDeg + 0.22f * dynamicTipDeg + 0.25f * naturalArchDeg) * kDegToRad;
    out.segPitchRad[4] = (0.10f * dynamicTipDeg) * kDegToRad;
    out.segPitchRad[5] = 0.0f;

    // Yaw distributed smoothly across base (75%) + mid segments (25%) for curved lateral flex instead of rigid hinge
    const float totalYawRad = std::clamp(in.aimYawRad + st.yawOffRad, -0.52f, 0.52f);
    if (ppaEnabled && strength > 0.01f) {
        out.segYawRad[0] = totalYawRad * 0.76f;
        out.segYawRad[1] = totalYawRad * 0.14f;
        out.segYawRad[2] = totalYawRad * 0.07f;
        out.segYawRad[3] = totalYawRad * 0.03f;
        out.segYawRad[4] = 0.0f;
        out.segYawRad[5] = 0.0f;
    } else {
        out.segYawRad[0] = in.aimYawRad;
        for (int k = 1; k < kBoneCount; ++k) out.segYawRad[k] = 0.0f;
    }

    // 6. Length & Girth scaling (erection ramp + climax traveling arterial wave + subtle thrust elasticity)
    const float baseLenMult = (1.0f + (kErectLenMult - 1.0f) * st.erectCur) * std::clamp(in.aimLenBoost, 1.0f, 1.12f);
    const float thrustElastic = ppaEnabled
                                    ? std::clamp(-st.thrustVelSmooth * 0.0055f * strength * st.depthSmooth, -0.025f, 0.025f)
                                    : 0.0f;

    out.segLenMult[0] = 1.0f;
    for (int k = 1; k < kBoneCount; ++k) {
        // Traveling base -> tip arterial pulse wave during climax
        float waveBoost = 0.0f;
        if (in.isClimaxing && ppaEnabled && strength > 0.01f) {
            const float phaseLag = static_cast<float>(k - 1) * 0.42f;
            const float decay    = std::exp(-climaxAge * 0.24f);
            const float w        = 0.5f + 0.5f * std::sin(climaxAge * kTau * 1.95f - phaseLag);
            waveBoost            = 0.045f * std::pow(w, 1.5f) * decay * std::min(strength, 1.5f);
        }
        out.segLenMult[k] = std::clamp(baseLenMult + thrustElastic + waveBoost, 0.96f, 1.85f);
    }

    const float girthBoost = 1.0f + 0.045f * climaxPulse;
    out.girthScale[0] = 1.0f + (kErectGirth[0] - 1.0f) * st.erectCur;
    out.girthScale[1] = (1.0f + (kErectGirth[1] - 1.0f) * st.erectCur) * girthBoost;
    out.girthScale[2] = (1.0f + (kErectGirth[2] - 1.0f) * st.erectCur) * girthBoost;

    // 7. Scrotum tuck + climax rhythmic cremaster contraction
    const float downFade = 1.0f - smoothstep01((-totalPitchDeg - 15.0f) / 40.0f);
    const float climaxTuck = 0.007f * climaxPulse;
    out.scrotumLiftX = -(0.008f * downFade * st.erectCur + climaxTuck);
    out.scrotumFwdY  =  (0.006f * downFade * st.erectCur + 0.003f * climaxPulse);

    return out;
}

// Convenience pose-thread wrapper using g_states[actorIdx] + global atomics
inline PpaOutput updateActor(int actorIdx, const PpaInput& in) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) {
        PpaActorState dummy{};
        return stepActor(dummy, in, false, 0.0f);
    }
    int   impactPartner = -1;
    float impactMag     = 0.0f;
    const PpaOutput res = stepActor(
        g_states[actorIdx],
        in,
        g_enabled.load(std::memory_order_relaxed),
        g_strength.load(std::memory_order_relaxed),
        &impactPartner,
        &impactMag);
    if (impactPartner >= 0 && impactMag > 0.01f) {
        publishThrustImpulse(impactPartner, impactMag);
    }
    return res;
}

}  // namespace ostim::ppa
