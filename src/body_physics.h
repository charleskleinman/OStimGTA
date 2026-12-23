// src/body_physics.h — Real-time 3D spring-damper + relative-gravity soft-tissue body physics.
//
// Why this is needed:
//   OStimGTA keeps scene actors in TASK_STAND_STILL and injects poses in a post-hook on SkeletonPose/PoseJob,
//   so GTA VI's native secondary-motion solver never sees OStim animation motion or body orientation, and
//   lockSoftTissueBones() pins SEC_*/MH_* bones to static bind pose.
//
// How it works (lock-free, zero heap allocations, reload-safe, framerate-independent):
//   - Runs right after the first guardedSkelUpdate(skelObj), when every parent bone's current object-space
//     transform (parentObjQ, parentObjT) is already computed in buf + (n + 1 + parentSlot) * 48.
//   - Tracks each soft-tissue center of mass in ped object space via a sub-stepped semi-implicit Euler
//     damped harmonic oscillator (stiffness k, damping c), driven by:
//       1) Real 3D translational + rotational inertia of the parent bone (thrusts, bounces, hip rolls, arcs).
//       2) Relative gravity: dg_local = g_cur_local - g_bind_local, so standing upright preserves the exact
//          sculpted bind shape while bending over (doggy) hangs naturally downward and lying supine (missionary)
//          flattens and spreads slightly toward the sides.
//       3) Live ped morph scales (BM_L/R_Breast, BM_L/R_Butt): larger tissue has slightly lower natural
//          frequency and greater gravity sag/travel; smaller tissue is firmer.
//   - Same-frame guard (dt < 2 ms) re-applies cached local deltas without double-stepping across passes.
//   - Included by skeleton_engine.h only (inside namespace ostim::skel, after math/qmath/ActorPoseSlot).
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ostim::skel {

inline std::atomic<bool>  g_enableBodyPhysics{true};
inline std::atomic<float> g_bodyPhysicsStrength{1.0f};  // 0.0 .. 2.0 (default 1.0)
inline std::atomic<bool>  g_enableBreathingAndSpasms{true};
inline std::atomic<bool>  g_sceneFrozen{false};         // PhotoMode Freeze-Frame hold

enum BodyPhysNode : int {
    kPhysBreastL   = 0,  // SEC_L_Full_Breast (fallback: BM_L_Breast)
    kPhysBreastR   = 1,  // SEC_R_Full_Breast (fallback: BM_R_Breast)
    kPhysButtL     = 2,  // MH_L_Butt
    kPhysButtR     = 3,  // MH_R_Butt
    kPhysBellyMid  = 4,  // BM_Stomach
    kPhysBellyLow  = 5,  // BM_Stomach_low
    kPhysScrotum   = 6,  // MH_C_Scrotum (male only)
    kPhysNodeCount = 7
};

struct BodyPhysNodeRig {
    int16_t slot           = -1;  // local pose buffer slot of driven bone
    int16_t parentSlot     = -1;  // object-space buffer slot of parent bone
    int16_t scaleSlot      = -1;  // local buffer slot of morph-scale bone (e.g. BM_L_Breast, BM_L_Butt)
    uint8_t isAdditive     = 0;   // 0 = relative to bindLocalQ/T, 1 = additive on top of helper_rules output
    uint8_t active         = 0;
    float   bindParentObjQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float   bindLocalQ[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
    float   bindLocalT[3]     = {0.0f, 0.0f, 0.0f};
    float   comParentLocal[3] = {0.0f, 0.0f, 0.0f};  // center-of-mass offset in parent-local frame
};

struct BodyPhysicsRig {
    BodyPhysNodeRig nodes[kPhysNodeCount];
    bool            anyActive = false;
};

struct BodyPhysNodeState {
    float massPos[3]    = {};
    float massVel[3]    = {};
    float lastLocalT[3] = {};
    float lastLocalQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    bool  valid         = false;
    bool  hasCached     = false;
};

struct BodyPhysicsState {
    std::atomic<uintptr_t> skelObj{0};
    double                 lastSec       = 0.0;
    float                  breathPhase   = 0.0f;
    float                  spasmPhase    = 0.0f;
    bool                   init          = false;
    BodyPhysNodeState      nodes[kPhysNodeCount];
};

inline BodyPhysicsState g_bodyPhysState[kMaxActors];

namespace body_phys_detail {

inline float softClamp(float v, float lo, float hi) {
    if (v >= 0.0f) {
        if (hi <= 1e-6f) return 0.0f;
        return hi * std::tanh(v / hi);
    }
    const float negLim = -lo;
    if (negLim <= 1e-6f) return 0.0f;
    return -negLim * std::tanh((-v) / negLim);
}

inline void rotVecToQuat(float rx, float ry, float rz, float outQ[4]) {
    const float ang = std::sqrt(rx * rx + ry * ry + rz * rz);
    if (ang < 1e-6f) {
        outQ[0] = 0.0f; outQ[1] = 0.0f; outQ[2] = 0.0f; outQ[3] = 1.0f;
        return;
    }
    const float half = 0.5f * ang;
    const float s    = std::sin(half) / ang;
    outQ[0] = rx * s;
    outQ[1] = ry * s;
    outQ[2] = rz * s;
    outQ[3] = std::cos(half);
}

struct NodeParams {
    float freqHz;       // natural oscillation frequency (Hz)
    float dampingRatio; // zeta: 0.25-0.45 = soft lively bounce
    float gravSag;      // gravity shift scale (m) per unit dg
    float gain;         // displacement multiplier
    float minX, maxX;   // local X soft-clamp (m)
    float minY, maxY;   // local Y soft-clamp (m)
    float minZ, maxZ;   // local Z soft-clamp (m)
    float transShare;   // fraction of dispLocal applied as translation
    float rotLever;     // lever arm L (m) for pendulum rotation (0 = pure translation)
    float rotShare;     // multiplier on pendulum rotation
    float maxRotRad;    // max angular deflection (rad)
    float supineSpread; // lateral spread when lying supine (+1 for L breast, -1 for R breast, 0 otherwise)
};

inline NodeParams paramsForNode(int nodeIdx, bool isMale) {
    switch (nodeIdx) {
        case kPhysBreastL:
        case kPhysBreastR:
            // SEC_L/R_Full_Breast local frame: +X = Up, +Y = Outward/Forward, +Z = Lateral (+Z outward on L, -Z outward on R)
            return {
                3.2f, 0.28f, 0.018f, 1.00f,
                -0.032f, 0.028f,   // down/up
                -0.014f, 0.032f,   // into chest / outward hang
                -0.024f, 0.024f,   // lateral
                0.65f, 0.075f, 0.85f, 0.38f,
                (nodeIdx == kPhysBreastL) ? 0.008f : -0.008f
            };
        case kPhysButtL:
        case kPhysButtR:
            // MH_L/R_Butt local frame: +X = Down, +Y = Forward (into pelvis), -Y = Backward (outward), +Z = Right
            return {
                4.0f, 0.34f, 0.008f, isMale ? 0.35f : 1.00f,
                -0.018f, 0.018f,   // up/down
                -0.022f, 0.010f,   // outward (-Y) / into pelvis (+Y)
                -0.016f, 0.016f,   // lateral
                1.00f, 0.0f, 0.0f, 0.0f,
                0.0f
            };
        case kPhysBellyMid:
        case kPhysBellyLow:
            // BM_Stomach / BM_Stomach_low local frame: +X = Up, +Y = Forward (outward), +Z = Left
            return {
                4.5f, 0.42f, 0.004f, isMale ? 0.60f : 0.85f,
                -0.008f, 0.008f,
                -0.005f, 0.009f,
                -0.007f, 0.007f,
                1.00f, 0.0f, 0.0f, 0.0f,
                0.0f
            };
        case kPhysScrotum:
        default:
            return {
                3.0f, 0.30f, 0.010f, 0.90f,
                -0.012f, 0.012f,
                -0.012f, 0.012f,
                -0.012f, 0.012f,
                1.00f, 0.0f, 0.0f, 0.0f,
                0.0f
            };
    }
}

// Pure helper computing procedural breathing expansion & orgasm spasm velocity/displacement
// for any soft-tissue node (0=BreastL, 1=BreastR, 2=ButtL, 3=ButtR, 4=BellyMid, 5=BellyLow, 6=Scrotum).
struct VitalMotion {
    float breathOutY = 0.0f;  // local outward (+Y) expansion (meters)
    float breathUpX  = 0.0f;  // local upward (+X for breast/belly) lift (meters)
    float spasmVelX  = 0.0f;  // parent-local velocity kick X (m/s)
    float spasmVelY  = 0.0f;  // parent-local velocity kick Y (m/s)
    float spasmVelZ  = 0.0f;  // parent-local velocity kick Z (m/s)
};

inline VitalMotion evalBreathingAndSpasm(int nodeIdx,
                                         float breathPhase,
                                         float spasmPhase,
                                         float excitement01,
                                         float stamina01,
                                         bool isClimaxing,
                                         bool isAfterglow,
                                         float thrustImpulse) {
    VitalMotion out{};
    const float exc = std::clamp(excitement01, 0.0f, 1.0f);
    const float fat = 1.0f - std::clamp(stamina01, 0.0f, 1.0f);

    // Organic asymmetric breathing wave (inhale slightly quicker than exhale)
    const float rawB = std::sin(breathPhase) + 0.18f * std::sin(2.0f * breathPhase - 0.6f);
    const float bAmp = (0.35f + 0.65f * exc + 0.45f * fat) * (isAfterglow ? 1.25f : 1.0f);

    if (nodeIdx == kPhysBellyMid || nodeIdx == kPhysBellyLow) {
        const float bellyScale = (nodeIdx == kPhysBellyMid) ? 0.0052f : 0.0036f;
        out.breathOutY = rawB * bellyScale * bAmp;
        out.breathUpX  = rawB * (bellyScale * 0.25f) * bAmp;
    } else if (nodeIdx == kPhysBreastL || nodeIdx == kPhysBreastR) {
        // Subtle ribcage rise/fall coupled to breathing
        out.breathOutY = rawB * 0.0030f * bAmp;
        out.breathUpX  = rawB * 0.0038f * bAmp;
    }

    // Orgasm body tremors/shudders (multi-harmonic velocity impulses into spring mass)
    if (isClimaxing || isAfterglow) {
        const float sideSign = (nodeIdx == kPhysBreastR || nodeIdx == kPhysButtR) ? -1.0f : 1.0f;
        const float env = isClimaxing ? 1.0f : 0.22f;
        const float s1 = std::sin(spasmPhase);
        const float s2 = std::sin(spasmPhase * 2.17f + sideSign * 0.8f);
        const float pulse = (0.65f * s1 + 0.35f * s2) * env;
        if (nodeIdx == kPhysBreastL || nodeIdx == kPhysBreastR) {
            out.spasmVelX = pulse * 0.14f;
            out.spasmVelY = pulse * 0.10f;
            out.spasmVelZ = sideSign * s2 * 0.06f * env;
        } else if (nodeIdx == kPhysButtL || nodeIdx == kPhysButtR) {
            out.spasmVelX = pulse * 0.11f;
            out.spasmVelY = -pulse * 0.09f;
        } else if (nodeIdx == kPhysBellyMid || nodeIdx == kPhysBellyLow) {
            out.spasmVelY = pulse * 0.08f;
        }
    }

    // Coupled PPA deep-thrust impact impulse (transferred from penetrating partner into glutes/breasts/belly)
    if (thrustImpulse > 0.01f) {
        const float imp = std::clamp(thrustImpulse, 0.0f, 1.25f);
        if (nodeIdx == kPhysButtL || nodeIdx == kPhysButtR) {
            out.spasmVelY -= imp * 0.28f;  // outward shockwave (-Y is backward/outward on MH_Butt)
            out.spasmVelX -= imp * 0.12f;
        } else if (nodeIdx == kPhysBreastL || nodeIdx == kPhysBreastR) {
            out.spasmVelX += imp * 0.22f;  // upward bounce
            out.spasmVelY += imp * 0.14f;
        } else if (nodeIdx == kPhysBellyMid || nodeIdx == kPhysBellyLow) {
            out.spasmVelY += imp * 0.10f;
        }
    }
    return out;
}

}  // namespace body_phys_detail

// Runs on the pose thread right after the first guardedSkelUpdate(skelObj).
// Returns true if any bone in `buf` was modified (caller should run guardedSkelUpdate(skelObj) again).
template <typename ActorSlotT>
inline bool applyBodyPhysics(const ActorSlotT& actor,
                             int actorIdx,
                             uintptr_t skelObj,
                             uintptr_t buf,
                             int n,
                             double nowSec) {
    if (!g_enableBodyPhysics.load(std::memory_order_relaxed)) return false;
    const float strength = std::clamp(g_bodyPhysicsStrength.load(std::memory_order_relaxed), 0.0f, 2.0f);
    if (strength <= 0.01f) return false;
    if (!actor.bodyPhys.anyActive || actorIdx < 0 || actorIdx >= kMaxActors) return false;

    BodyPhysicsState& st = g_bodyPhysState[actorIdx];
    const uintptr_t prevSkel = st.skelObj.load(std::memory_order_acquire);
    const double dtRaw = (st.init && st.lastSec > 0.0) ? (nowSec - st.lastSec) : 0.0;
    const bool frozen    = g_sceneFrozen.load(std::memory_order_relaxed);
    const bool fresh     = (!st.init || prevSkel != skelObj || dtRaw < 0.0 || dtRaw > 0.25);
    const bool sameFrame = frozen || (!fresh && dtRaw < 0.002);
    const float dtTotal  = sameFrame ? 0.0f : static_cast<float>(std::min(dtRaw, 0.05));

    // World-down unit vector in ped object space (character -Z mapped via actor.qBasis).
    const float charDown[3] = {0.0f, 0.0f, -1.0f};
    float gWorldObj[3] = {0.0f, 0.0f, -1.0f};
    math::qrot(actor.qBasis, charDown, gWorldObj);

    const bool isMale = actor.penis.isMale;
    const bool enableVitals = g_enableBreathingAndSpasms.load(std::memory_order_relaxed);
    const float exc01       = std::clamp(actor.facial.excitement01, 0.0f, 1.0f);
    const float stam01      = std::clamp(actor.facial.stamina01, 0.0f, 1.0f);
    const bool  isClimax    = actor.facial.isClimaxing;
    const bool  isAfterglow = actor.facial.isAfterglow;

    // Consume any coupled PPA deep-thrust impact impulse once per unique frame
    const float thrustImpulse = (!sameFrame && enableVitals) ? ostim::ppa::consumeThrustImpulse(actorIdx) : 0.0f;

    if (fresh) {
        st.breathPhase = static_cast<float>(actorIdx) * 1.37f;
        st.spasmPhase  = static_cast<float>(actorIdx) * 2.11f;
    } else if (dtTotal > 1e-5f && enableVitals) {
        const float fatigue = 1.0f - stam01;
        const float breathHz = isAfterglow ? (0.36f + 0.18f * fatigue)
                             : isClimax    ? 1.15f
                                           : (0.28f + 0.38f * exc01 + 0.20f * fatigue);
        st.breathPhase += dtTotal * breathHz * 6.283185307f;
        if (st.breathPhase > 628.31853f) st.breathPhase -= 628.31853f;

        const float spasmHz = isClimax ? 3.85f : 2.10f;
        st.spasmPhase += dtTotal * spasmHz * 6.283185307f;
        if (st.spasmPhase > 628.31853f) st.spasmPhase -= 628.31853f;
    }

    bool anyModified = false;

    for (int i = 0; i < kPhysNodeCount; ++i) {
        const BodyPhysNodeRig& rig = actor.bodyPhys.nodes[i];
        if (!rig.active) continue;
        if (rig.slot < 0 || rig.slot >= n || rig.parentSlot < 0 || rig.parentSlot >= n) continue;

        // Skip female-only breasts on males, and male-only scrotum on females.
        if (isMale && (i == kPhysBreastL || i == kPhysBreastR)) continue;
        if (!isMale && i == kPhysScrotum) continue;

        float* dst = reinterpret_cast<float*>(buf + static_cast<size_t>(rig.slot) * 48);
        BodyPhysNodeState& ns = st.nodes[i];

        auto writePhysicsDelta = [&]() {
            if (rig.isAdditive) {
                dst[4] += ns.lastLocalT[0];
                dst[5] += ns.lastLocalT[1];
                dst[6] += ns.lastLocalT[2];
            } else {
                // Compose additively onto dst[0..6] (already freshly written by lockSoftTissueBones / scrotum rig
                // with this ped's morphed rest pose + helper offsets) so body morphs are never overwritten!
                float qBase[4];
                if (std::isfinite(dst[0] + dst[1] + dst[2] + dst[3])) {
                    qBase[0] = dst[0]; qBase[1] = dst[1]; qBase[2] = dst[2]; qBase[3] = dst[3];
                } else {
                    qBase[0] = rig.bindLocalQ[0]; qBase[1] = rig.bindLocalQ[1];
                    qBase[2] = rig.bindLocalQ[2]; qBase[3] = rig.bindLocalQ[3];
                }
                qmath::normalize(qBase);
                float qOut[4];
                math::qmul(qBase, ns.lastLocalQ, qOut);
                qmath::normalize(qOut);
                dst[0] = qOut[0]; dst[1] = qOut[1]; dst[2] = qOut[2]; dst[3] = qOut[3];
                if (std::isfinite(dst[4] + dst[5] + dst[6])) {
                    dst[4] += ns.lastLocalT[0];
                    dst[5] += ns.lastLocalT[1];
                    dst[6] += ns.lastLocalT[2];
                } else {
                    dst[4] = rig.bindLocalT[0] + ns.lastLocalT[0];
                    dst[5] = rig.bindLocalT[1] + ns.lastLocalT[1];
                    dst[6] = rig.bindLocalT[2] + ns.lastLocalT[2];
                }
            }
        };

        if (sameFrame && ns.hasCached) {
            writePhysicsDelta();
            anyModified = true;
            continue;
        }

        // Read current-frame parent object-space transform from the post-SkelUpdate object array.
        const float* parObj = reinterpret_cast<const float*>(buf + static_cast<size_t>(n + 1 + rig.parentSlot) * 48);
        if (!std::isfinite(parObj[0] + parObj[1] + parObj[2] + parObj[3] + parObj[4] + parObj[5] + parObj[6])) {
            continue;
        }
        float parQ[4] = {parObj[0], parObj[1], parObj[2], parObj[3]};
        qmath::normalize(parQ);
        const float parT[3] = {parObj[4], parObj[5], parObj[6]};

        // Live body-morph scale (e.g. BM_L_Breast or BM_L_Butt) adjusts inertia & gravity sag naturally.
        float morphScale = 1.0f;
        if (rig.scaleSlot >= 0 && rig.scaleSlot < n) {
            const float* sc = reinterpret_cast<const float*>(buf + static_cast<size_t>(rig.scaleSlot) * 48);
            if (std::isfinite(sc[8] + sc[9] + sc[10])) {
                morphScale = std::clamp((sc[8] + sc[9] + sc[10]) / 3.0f, 0.65f, 1.80f);
            }
        }

        const body_phys_detail::NodeParams p = body_phys_detail::paramsForNode(i, isMale);
        const float ampScale   = p.gain * strength;
        const float morphAmp   = 0.70f + 0.30f * morphScale;  // larger breasts/glutes -> slightly more travel
        const float freqScale  = std::pow(morphScale, -0.30f); // larger mass -> slightly lower frequency
        const float omega      = 6.283185307f * p.freqHz * freqScale;
        const float kSpring    = omega * omega;
        const float cDamp      = 2.0f * p.dampingRatio * omega;

        // Center of mass in ped object space.
        float comOffObj[3];
        math::qrot(parQ, rig.comParentLocal, comOffObj);
        const float comObj[3] = {parT[0] + comOffObj[0], parT[1] + comOffObj[1], parT[2] + comOffObj[2]};

        // Relative gravity offset in parent-local space (zero when standing upright in bind pose).
        float parQInv[4], bindParQInv[4];
        math::qconj(parQ, parQInv);
        math::qconj(rig.bindParentObjQ, bindParQInv);
        float gCurLocal[3], gBindLocal[3];
        math::qrot(parQInv, gWorldObj, gCurLocal);
        math::qrot(bindParQInv, gWorldObj, gBindLocal);

        const float gravMul = p.gravSag * ampScale * morphAmp;
        float gravOffLocal[3] = {
            (gCurLocal[0] - gBindLocal[0]) * gravMul,
            (gCurLocal[1] - gBindLocal[1]) * gravMul,
            (gCurLocal[2] - gBindLocal[2]) * gravMul
        };
        // Natural slight lateral parting of breasts when lying supine (gravity pulling along -Y).
        if (p.supineSpread != 0.0f && gCurLocal[1] < 0.0f) {
            gravOffLocal[2] += p.supineSpread * (-gCurLocal[1]) * ampScale * morphAmp;
        }

        float gravOffObj[3];
        math::qrot(parQ, gravOffLocal, gravOffObj);
        const float targetPos[3] = {comObj[0] + gravOffObj[0], comObj[1] + gravOffObj[1], comObj[2] + gravOffObj[2]};

        // Procedural breathing offset + climax shudder / thrust impact velocity impulses
        body_phys_detail::VitalMotion vm{};
        if (enableVitals) {
            vm = body_phys_detail::evalBreathingAndSpasm(
                i, st.breathPhase, st.spasmPhase, exc01, stam01, isClimax, isAfterglow, thrustImpulse);
            if (dtTotal > 1e-5f && (vm.spasmVelX != 0.0f || vm.spasmVelY != 0.0f || vm.spasmVelZ != 0.0f)) {
                const float kickLocal[3] = {vm.spasmVelX, vm.spasmVelY, vm.spasmVelZ};
                float kickObj[3];
                math::qrot(parQ, kickLocal, kickObj);
                const float kickGain = std::min(strength, 1.5f);
                // Continuous spasms scale with dt; one-shot thrust impulse injects direct velocity step
                const float kScale = (thrustImpulse > 0.01f) ? (0.45f * kickGain) : (dtTotal * 4.5f * kickGain);
                ns.massVel[0] += kickObj[0] * kScale;
                ns.massVel[1] += kickObj[1] * kScale;
                ns.massVel[2] += kickObj[2] * kScale;
            }
        }

        // Teleport / stage-transition / first-frame guard.
        const float jumpDx = targetPos[0] - ns.massPos[0];
        const float jumpDy = targetPos[1] - ns.massPos[1];
        const float jumpDz = targetPos[2] - ns.massPos[2];
        const float jumpSq = jumpDx * jumpDx + jumpDy * jumpDy + jumpDz * jumpDz;
        if (fresh || !ns.valid || !std::isfinite(jumpSq) || jumpSq > 0.35f * 0.35f) {
            ns.massPos[0] = targetPos[0];
            ns.massPos[1] = targetPos[1];
            ns.massPos[2] = targetPos[2];
            ns.massVel[0] = 0.0f;
            ns.massVel[1] = 0.0f;
            ns.massVel[2] = 0.0f;
            ns.valid      = true;
        } else if (dtTotal > 1e-5f) {
            // Sub-stepped semi-implicit Euler for unconditional stability at any framerate (30..240+ FPS).
            constexpr float kMaxStep = 1.0f / 120.0f;
            const int steps = std::clamp(static_cast<int>(std::ceil(dtTotal / kMaxStep)), 1, 6);
            const float h = dtTotal / static_cast<float>(steps);
            for (int s = 0; s < steps; ++s) {
                const float ax = kSpring * (targetPos[0] - ns.massPos[0]) - cDamp * ns.massVel[0];
                const float ay = kSpring * (targetPos[1] - ns.massPos[1]) - cDamp * ns.massVel[1];
                const float az = kSpring * (targetPos[2] - ns.massPos[2]) - cDamp * ns.massVel[2];
                ns.massVel[0] += ax * h;
                ns.massVel[1] += ay * h;
                ns.massVel[2] += az * h;
                ns.massPos[0] += ns.massVel[0] * h;
                ns.massPos[1] += ns.massVel[1] * h;
                ns.massPos[2] += ns.massVel[2] * h;
            }
            // Keep simulated mass bounded within a 6 cm sphere around targetPos so velocity spikes never explode.
            const float ex = ns.massPos[0] - targetPos[0];
            const float ey = ns.massPos[1] - targetPos[1];
            const float ez = ns.massPos[2] - targetPos[2];
            const float e2 = ex * ex + ey * ey + ez * ez;
            constexpr float kMaxExcursion = 0.06f;
            if (e2 > kMaxExcursion * kMaxExcursion) {
                const float invE = kMaxExcursion / std::sqrt(e2);
                ns.massPos[0] = targetPos[0] + ex * invE;
                ns.massPos[1] = targetPos[1] + ey * invE;
                ns.massPos[2] = targetPos[2] + ez * invE;
                ns.massVel[0] *= 0.5f;
                ns.massVel[1] *= 0.5f;
                ns.massVel[2] *= 0.5f;
            }
        }

        // Total displacement relative to neutral comObj: includes both dynamic inertia and gravity shift.
        const float dynScale = ampScale * morphAmp;
        const float dispObj[3] = {
            (ns.massPos[0] - targetPos[0]) * dynScale + gravOffObj[0],
            (ns.massPos[1] - targetPos[1]) * dynScale + gravOffObj[1],
            (ns.massPos[2] - targetPos[2]) * dynScale + gravOffObj[2]
        };

        float dispLocal[3];
        math::qrot(parQInv, dispObj, dispLocal);
        if (!std::isfinite(dispLocal[0] + dispLocal[1] + dispLocal[2])) continue;

        const float limScale = std::min(1.35f, 0.75f + 0.25f * strength) * morphAmp;
        const float dx = body_phys_detail::softClamp(dispLocal[0] + vm.breathUpX,  p.minX * limScale, p.maxX * limScale);
        const float dy = body_phys_detail::softClamp(dispLocal[1] + vm.breathOutY, p.minY * limScale, p.maxY * limScale);
        const float dz = body_phys_detail::softClamp(dispLocal[2], p.minZ * limScale, p.maxZ * limScale);

        ns.lastLocalT[0] = dx * p.transShare;
        ns.lastLocalT[1] = dy * p.transShare;
        ns.lastLocalT[2] = dz * p.transShare;

        if (p.rotLever > 1e-4f) {
            // Pendulum rotation of the +Y outward axis toward (dx, 0, dz): cross((0,1,0), (dx,0,dz)) = (dz, 0, -dx).
            const float invL = p.rotShare / p.rotLever;
            const float rx = body_phys_detail::softClamp( dz * invL, -p.maxRotRad, p.maxRotRad);
            const float rz = body_phys_detail::softClamp(-dx * invL, -p.maxRotRad, p.maxRotRad);
            body_phys_detail::rotVecToQuat(rx, 0.0f, rz, ns.lastLocalQ);
        } else {
            ns.lastLocalQ[0] = 0.0f;
            ns.lastLocalQ[1] = 0.0f;
            ns.lastLocalQ[2] = 0.0f;
            ns.lastLocalQ[3] = 1.0f;
        }
        ns.hasCached = true;

        writePhysicsDelta();
        anyModified = true;
    }

    if (fresh) {
        st.skelObj.store(skelObj, std::memory_order_release);
        st.init = true;
    }
    if (!sameFrame) {
        st.lastSec = nowSec;
    }
    return anyModified;
}

}  // namespace ostim::skel
