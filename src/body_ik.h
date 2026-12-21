// src/body_ik.h — Head/neck (mouth contact) and leg (planted feet) IK on top of the retargeted pose.
//
// GTA VI torsos, necks and legs have other proportions than the Skyrim rig, so copying rotations 1:1 leaves the
// mouth beside its target and lets a foot sink or slide that is planted in the source clip. Both solvers rebuild the
// source contact with reconstructSkyrimPose(), find the same spot on the GTA bodies (evalGtaContactFK) and turn a
// few joints towards it.
//
//   - applyBodyIK() runs after the hand contact IK and before the bones are written. It turns the authored slot
//     rotations of the sampled pose (Spine2, Neck, Head, Thigh, Calf), so every bone that is retargeted from them,
//     the frame sync and the copy jobs follow by themselves. Pelvis, lower spine and both roots never change; feet
//     and toes keep their world orientation.
//   - The hand IK is solved on uncorrected rigs. Where a correction moves the shoulders, or the body part a hand
//     rests on, the arm is re-aimed by exactly that shift (handShift), so hand contacts survive.
//   - Everything is a pure function of (published state, time): no feedback from posed skeletons, hence no
//     oscillation. Two kissing actors are solved as a pair from the same inputs on both pose threads.
//   - No allocation and no locks. Included by skeleton_engine.h only (needs its rig types).
#pragma once

namespace ostim::skel {

inline std::atomic<bool> g_enableHeadIK{true};
inline std::atomic<bool> g_enableLegIK{true};

// Rotations in the actor's character space, multiplied in front of the authored rotation of a pose slot.
struct BodyIkDeltas {
    enum : int { kSpine2, kNeck, kHead, kLThigh, kRThigh, kLCalf, kRCalf, kCount };
    float q[kCount][4];
    BodyIkDeltas() {
        for (auto& r : q) { r[0] = r[1] = r[2] = 0.0f; r[3] = 1.0f; }
    }
    static bool moves(const float r[4]) { return std::fabs(r[3]) < 0.9999999f; }
    bool any() const {
        for (const auto& r : q) if (moves(r)) return true;
        return false;
    }
    template <typename PoseT>
    void applyTo(PoseT& pose) const {
        static constexpr uint8_t kSlot[kCount] = {SLOT_SPINE2, SLOT_NECK, SLOT_HEAD, SLOT_L_THIGH, SLOT_R_THIGH, SLOT_L_CALF, SLOT_R_CALF};
        for (int i = 0; i < kCount; ++i) {
            if (!moves(q[i]) || !pose.hasSlot[kSlot[i]]) continue;
            float t[4];
            math::qmul(q[i], pose.qDelta[kSlot[i]], t);
            qmath::normalize(t);
            std::memcpy(pose.qDelta[kSlot[i]], t, 16);
        }
    }
};

namespace bodyik {

// Source lips in the Skyrim head frame: fitted over all 133 two-person lip-kiss scenes, where it brings the two
// mouths within 1.4 cm (median). The height agrees with the mouth height used for actor scaling.
static constexpr float kSkyMouth[3] = {0.0f, 0.130f, -0.048f};

static constexpr float kPenalty     = 1e-3f;  // m^2 / rad^2, see headSweep()
static constexpr int   kSweeps      = 8;
static constexpr float kSpineMax    = 0.14f;  // 8 deg upper-chest lean, kiss / oral actions only
static constexpr float kNeckMax     = 0.42f;  // 24 deg at the top neck bone
static constexpr float kHeadMax     = 0.42f;  // 24 deg against the authored head orientation
static constexpr float kHeadRelMax  = 0.30f;  // 17 deg between neck top and head
static constexpr float kNeckBendMax = 1.22f;  // 70 deg chest-to-head bend; never pushed further than authored
static constexpr float kThighMax    = 0.45f;  // 26 deg
static constexpr float kCalfMax     = 0.70f;  // 40 deg
static constexpr float kMaxHandShift = 0.12f;

inline void clampVec(float v[3], float maxLen) {
    const float l = math::vlen(v);
    if (l > maxLen) for (int k = 0; k < 3; ++k) v[k] *= maxLen / l;
}

inline float quatAngle(const float q[4]) { return 2.0f * std::acos(std::min(1.0f, std::fabs(q[3]))); }

// Yaw of the actor inside the scene frame (see evalGtaContactFK).
inline void yawQuat(const ActorPoseSlot& a, float q[4]) {
    const float h = 0.5f * a.sceneLocalYawRad;
    q[0] = 0.0f; q[1] = 0.0f; q[2] = std::sin(h); q[3] = std::cos(h);
}

// Scene-space orientation delta of a pose slot.
template <typename PoseT>
inline void slotQuat(const PoseT& pose, const float qYaw[4], int slot, float out[4]) {
    const float* q = (pose.hasSlot[slot] != 0) ? pose.qDelta[slot] : pose.rootRotDelta;
    math::qmul(qYaw, q, out);
}

// ---------------------------------------------------------------------------------------------------------------
//  Head and neck
// ---------------------------------------------------------------------------------------------------------------
// Joints above the lowest bone that follows Spine2: upper spine, neck0..2, head, lips.
struct HeadChain {
    static constexpr int kMaxSeg = 9;
    int   n               = 0;   // 0 = unusable
    float base[3]         = {};  // scene space, never moves
    float seg[kMaxSeg][3] = {};  // joint i -> joint i+1 at bind, character axes, entity scale applied
    float blend[kMaxSeg]  = {};
    bool  isNeck[kMaxSeg] = {};  // blend Spine2 -> Neck (else Spine1 -> Spine2)
    float mouth[3]        = {};  // head joint -> lips at bind
    float q[4][4]         = {};  // authored scene-space rotations: Spine1, Spine2, Neck, Head
    float rv[3][3]        = {};  // solution so far for Spine2, Neck, Head (rotation vectors, scene space)
    float lips0[3]        = {};  // uncorrected lips
    float lips[3]         = {};  // current lips
};

struct MouthGoal {
    float sum[3]       = {};    // weighted target
    float wSum         = 0.0f;
    float wPartnerHead = 0.0f;  // part of wSum that is attached to the coupled partner's head
    float gap          = 1e9f;  // source clearance to the closest partner surface
};

inline void turned(const float rv[3], const float q[4], float out[4]) {
    const float a = math::vlen(rv);
    if (a < 1e-7f) { std::memcpy(out, q, 16); return; }
    const float ax[3] = {rv[0] / a, rv[1] / a, rv[2] / a};
    float r[4];
    qmath::fromAxisAngle(ax, a, r);
    math::qmul(r, q, out);
}

// Forward kinematics with the bone blending of applyRetargetedBonesPass(). `lever` (Spine2, Neck, Head) receives the
// vectors that those rotations swing.
inline void updateLips(HeadChain& c, float (*lever)[3] = nullptr, float (*qOut)[4] = nullptr) {
    float qS2[4], qNk[4], qHd[4], m[3];
    turned(c.rv[0], c.q[1], qS2);
    turned(c.rv[1], c.q[2], qNk);
    turned(c.rv[2], c.q[3], qHd);
    math::qrot(qHd, c.mouth, m);
    float p[3] = {c.base[0], c.base[1], c.base[2]};
    if (lever) {
        for (int k = 0; k < 3; ++k) { lever[0][k] = 0.0f; lever[1][k] = 0.0f; lever[2][k] = m[k]; }
    }
    for (int i = 0; i < c.n; ++i) {
        const float b = c.blend[i];
        float q[4], s[3];
        if (c.isNeck[i]) qmath::slerp(qS2, qNk, b, q);
        else             qmath::slerp(c.q[0], qS2, b, q);
        math::qrot(q, c.seg[i], s);
        for (int k = 0; k < 3; ++k) {
            p[k] += s[k];
            if (lever) {
                lever[0][k] += s[k] * (c.isNeck[i] ? 1.0f - b : b);
                if (c.isNeck[i]) lever[1][k] += s[k] * b;
            }
        }
    }
    for (int k = 0; k < 3; ++k) c.lips[k] = p[k] + m[k];
    if (qOut) {
        std::memcpy(qOut[0], qS2, 16);
        std::memcpy(qOut[1], qNk, 16);
        std::memcpy(qOut[2], qHd, 16);
    }
}

template <typename PoseT>
inline void buildHeadChain(const ActorPoseSlot& a, const PoseT& pose, const float gta[kContactJointCount][3], HeadChain& c) {
    c = HeadChain{};
    const ContactRigCache& rig = a.contactRig;
    const float S = (a.entityScale > 0.25f) ? a.entityScale : 1.0f;
    for (int s : {SLOT_SPINE1, SLOT_SPINE2, SLOT_NECK, SLOT_HEAD}) if (!pose.hasSlot[s]) return;

    int node[HeadChain::kMaxSeg] = {}, cnt = 0;
    for (int k = rig.nodes[13].parNode; k >= 3 && k <= 12 && cnt < HeadChain::kMaxSeg; k = rig.nodes[k].parNode) {
        const ContactNode& cn = rig.nodes[k];
        const bool neck = cn.slotA == SLOT_SPINE2 && cn.slotB == SLOT_NECK;
        if (!cn.validBone || (!neck && cn.slotB != SLOT_SPINE2)) break;
        node[cnt++] = k;
    }
    if (cnt == 0 || rig.nodes[node[0]].slotB != SLOT_NECK) return;
    std::reverse(node, node + cnt);

    float qYaw[4];
    yawQuat(a, qYaw);
    for (int i = 0; i < 4; ++i) math::qmul(qYaw, pose.qDelta[SLOT_SPINE1 + i], c.q[i]);
    for (int i = 0; i < cnt; ++i) {
        const ContactNode& cn = rig.nodes[node[i]];
        const ContactNode& nx = rig.nodes[(i + 1 < cnt) ? node[i + 1] : 13];
        const float t[3] = {nx.defT[0] * S, nx.defT[1] * S, nx.defT[2] * S};
        float o[3];
        math::qrot(cn.qEffBindObj, t, o);
        math::qrot(a.qBasisInv, o, c.seg[i]);
        c.isNeck[i] = cn.slotB == SLOT_NECK;
        c.blend[i]  = (cn.slotA == cn.slotB) ? 1.0f : cn.blendT;
    }
    for (int k = 0; k < 3; ++k) c.mouth[k] = rig.mouthRelHead[k] * S;
    c.n = cnt;
    float m[3];
    updateLips(c);  // from a zero base: gives the offset lips - base
    math::qrot(c.q[3], c.mouth, m);
    for (int k = 0; k < 3; ++k) {
        c.base[k]  = gta[SLOT_HEAD][k] + m[k] - c.lips[k];
        c.lips0[k] = c.lips[k] = gta[SLOT_HEAD][k] + m[k];
    }
}

template <typename PoseT>
inline void skyMouth(const ActorPoseSlot& a, const PoseT& pose, const float sky[kContactJointCount][3], float out[3]) {
    const float sc = (a.actorScale > 0.25f) ? a.actorScale : 1.0f;
    const float off[3] = {kSkyMouth[0] * sc, kSkyMouth[1] * sc, kSkyMouth[2] * sc};
    float qYaw[4], q[4], r[3];
    yawQuat(a, qYaw);
    slotQuat(pose, qYaw, SLOT_HEAD, q);
    math::qrot(q, off, r);
    for (int k = 0; k < 3; ++k) out[k] = sky[SLOT_HEAD][k] + r[k];
}

// Scene actions (kiss / oral) widen the mouth's reach; setActorFacial() publishes the change as a timed fade.
inline float mouthActionGain(const FacialControlState& fc, double nowSec) {
    const float t = math::smoothstep(0.0f, 0.35f, static_cast<float>(nowSec - fc.mouthActionSec));
    return fc.mouthActionFrom + (fc.mouthActionTo - fc.mouthActionFrom) * t;
}

// Adds every spot of partner B that A's source mouth touches or nearly touches.
inline void addMouthTargets(const float skyMouthA[3], const float skyB[kContactJointCount][3], const float skyMouthB[3],
                            const float gtaB[kContactJointCount][3], const HeadChain& chainB,
                            float k, MouthGoal& g) {
    auto add = [&](const float src[3], const float dst[3], float clr, float score, bool onHead) {
        g.gap = std::min(g.gap, clr);
        const float w = std::exp(-score / 0.025f) + 1e-12f;
        for (int i = 0; i < 3; ++i) g.sum[i] += w * (dst[i] + k * (skyMouthA[i] - src[i]));
        g.wSum += w;
        if (onHead) g.wPartnerHead += w;
    };
    for (int si = 0; si < kPartnerSegCount; ++si) {
        if (si >= 6 && si <= 11) continue;  // arms are moved by the hand IK
        const ContactSegDef& seg = kPartnerSegs[si];
        float cp[3], t = 0.0f;
        math::closestPointOnSegment(skyMouthA, skyB[seg.jA], skyB[seg.jB], cp, t);
        const float d[3]   = {skyMouthA[0] - cp[0], skyMouthA[1] - cp[1], skyMouthA[2] - cp[2]};
        const float len    = math::vlen(d);
        const float clr    = std::max(0.0f, len - seg.rFlesh);
        const float* gA    = gtaB[seg.jA];
        const float* gB    = gtaB[seg.jB];
        const float dst[3] = {gA[0] + t * (gB[0] - gA[0]), gA[1] + t * (gB[1] - gA[1]), gA[2] + t * (gB[2] - gA[2])};
        add(cp, dst, clr, clr + 0.25f * len + 0.02f, si == 0);
    }
    if (chainB.n > 0) {  // lips on lips
        const float d[3] = {skyMouthA[0] - skyMouthB[0], skyMouthA[1] - skyMouthB[1], skyMouthA[2] - skyMouthB[2]};
        const float len  = math::vlen(d);
        add(skyMouthB, chainB.lips0, std::max(0.0f, len - 0.03f), 0.5f * len, true);
    }
    {   // genitals: rigid on the pelvis, reached from up to a penis length away
        const float d[3] = {skyMouthA[0] - skyB[0][0], skyMouthA[1] - skyB[0][1], skyMouthA[2] - skyB[0][2]};
        const float clr  = std::max(0.0f, math::vlen(d) - 0.24f);
        add(skyB[0], gtaB[0], clr, clr + 0.03f, false);
    }
}

inline float mouthWeight(const MouthGoal& g, float gain) {
    const float wNear = 0.7f * (1.0f - math::smoothstep(0.02f, 0.09f, g.gap));
    const float wAct  = 1.0f - math::smoothstep(0.07f, 0.20f, g.gap);
    return wNear + (std::max(wNear, wAct) - wNear) * gain;
}

// One sweep towards lips + e: chest, neck (carrying the head) and head (against the neck) are improved in turn, each
// by its own least-squares optimum inside its limit, so joints that hit a limit never push the others the wrong way.
// The penalty on the total rotation gives up directions the neck can hardly reach (along its own axis). Turning a
// joint about its own up axis is excluded.
inline void headSweep(HeadChain& c, const float e[3], float spineShare) {
    float L[3][3], Q[3][4], rest[3] = {e[0], e[1], e[2]}, rel[3];
    updateLips(c, L, Q);
    for (int k = 0; k < 3; ++k) {
        L[1][k] += L[2][k];
        rel[k] = c.rv[2][k] - c.rv[1][k];
    }
    static constexpr float kMax[3]    = {kSpineMax, kNeckMax, kHeadRelMax};
    static constexpr float kWeight[3] = {0.15f, 1.0f, 0.6f};
    float* rv[3] = {c.rv[0], c.rv[1], rel};
    for (int j = 0; j < 3; ++j) {
        const float limit = kMax[j] * ((j == 0) ? spineShare : 1.0f);
        if (limit < 1e-4f) { rv[j][0] = rv[j][1] = rv[j][2] = 0.0f; continue; }
        const float zAxis[3] = {0.0f, 0.0f, 1.0f};
        float up[3], own[3], b[3], Lp[3], now[3];
        math::qrot(Q[j], zAxis, up);
        math::vcross(rv[j], L[j], own);
        for (int k = 0; k < 3; ++k) rest[k] += own[k];  // what is left for this joint alone
        math::vcross(L[j], rest, b);
        const float bu = math::vdot(b, up), lu = math::vdot(L[j], up);
        for (int k = 0; k < 3; ++k) { b[k] -= bu * up[k]; Lp[k] = L[j][k] - lu * up[k]; }
        const float a = math::vdot(L[j], L[j]) + kPenalty / kWeight[j];
        const float g = math::vdot(Lp, b) / (a - math::vdot(Lp, Lp));
        for (int k = 0; k < 3; ++k) rv[j][k] = (b[k] + Lp[k] * g) / a;
        clampVec(rv[j], limit);
        math::vcross(rv[j], L[j], now);
        for (int k = 0; k < 3; ++k) rest[k] -= now[k];
    }
    for (int k = 0; k < 3; ++k) c.rv[2][k] = c.rv[1][k] + rel[k];
    clampVec(c.rv[2], kHeadMax);
    updateLips(c);
}

// Scale that keeps the chest-to-head bend within kNeckBendMax (or within the authored bend when that is larger).
inline float neckBendScale(HeadChain& c) {
    const float zAxis[3] = {0.0f, 0.0f, 1.0f};
    float Q[3][4], c0[3], h0[3], c1[3], h1[3];
    updateLips(c, nullptr, Q);
    math::qrot(c.q[1], zAxis, c0);
    math::qrot(c.q[3], zAxis, h0);
    math::qrot(Q[0], zAxis, c1);
    math::qrot(Q[2], zAxis, h1);
    const float a0  = std::acos(std::clamp(math::vdot(c0, h0), -1.0f, 1.0f));
    const float a1  = std::acos(std::clamp(math::vdot(c1, h1), -1.0f, 1.0f));
    const float cap = std::max(kNeckBendMax, a0 + 0.14f);
    return (a1 > cap) ? std::clamp((cap - a0) / (a1 - a0), 0.0f, 1.0f) : 1.0f;
}

// Moves my lips to their goal. When the goal hangs on the partner's head, the partner is solved alongside with the
// goal its own pose thread uses, so both sides split the distance the same way. Returns the final weight.
inline float solveHeads(HeadChain& me, const MouthGoal& gMe, float wMe, float lead, float gainMe,
                        HeadChain& pt, const MouthGoal& gPt, float wPt, float gainPt) {
    const float onHead = (pt.n > 0 && gMe.wSum > 0.0f) ? gMe.wPartnerHead / gMe.wSum : 0.0f;
    const float coupMe = onHead * lead;
    const float coupPt = (pt.n > 0 && gPt.wSum > 0.0f) ? gPt.wPartnerHead / gPt.wSum * lead : 0.0f;
    const float share  = 1.0f - 0.5f * onHead * (1.0f - lead);
    const bool  pair   = coupMe > 0.0f && wPt > 0.0f;
    const float step   = pair ? 1.0f / (1.0f + coupMe * coupPt * wMe * wPt) : 1.0f;
    for (int it = 0; it < kSweeps; ++it) {
        float eMe[3], ePt[3];
        for (int k = 0; k < 3; ++k) {
            eMe[k] = step * (me.lips0[k] + share * (gMe.sum[k] / gMe.wSum - me.lips0[k]) + (pair ? coupMe * wPt * (pt.lips[k] - pt.lips0[k]) : 0.0f) - me.lips[k]);
            ePt[k] = pair ? step * (gPt.sum[k] / gPt.wSum + coupPt * wMe * (me.lips[k] - me.lips0[k]) - pt.lips[k]) : 0.0f;
        }
        clampVec(eMe, 0.12f);
        headSweep(me, eMe, gainMe);
        if (pair) {
            clampVec(ePt, 0.12f);
            headSweep(pt, ePt, gainPt);
        }
    }
    return wMe * neckBendScale(me);
}

// ---------------------------------------------------------------------------------------------------------------
//  Legs
// ---------------------------------------------------------------------------------------------------------------
static constexpr float kSkyAnkleH = 0.0865f;  // source ankle joint above the sole (its toe joint lies on the ground)

struct FootGoal {
    float level      = 0.0f;  // 1 = source sole is horizontal
    float srcSole[3] = {};  // source contact point of the sole
    float gtaSole[3] = {};  // same point on the uncorrected GTA foot
    float sum[3]     = {};  // weighted partner-relative target of that point
    float wSum       = 0.0f;
    float gap        = 1e9f;
    float avoid[3]   = {};    // ankle offset that takes knee/calf out of partners (excess over Skyrim only)
    float avoidW     = 0.0f;
};

// Knee + calf against a partner's body capsules. GTA legs and torsos are proportioned differently from Skyrim
// (female thigh -17 %, torso -10 %), so a calf that only touched a partner in the source can sink 10 cm into him.
// Only the penetration beyond the source's is pushed out, through the ankle goal.
// Partner body for leg avoidance: the 7 torso/head/thigh capsules plus both upper arms and forearms (a leg held
// up against a partner meets his shoulder and arm first; measured 2026-12-18: torso-only capsules saw 3 mm).
static constexpr int kLegAvoidCaps = kAvoidCapsPerPartner + 4;
inline void buildLegAvoidCapsules(const float j[kContactJointCount][3], float posScale, float bodyScale,
                                  AvoidCapsule out[kLegAvoidCaps],
                                  const bodysurf::Rig* surf = nullptr, float entScale = 1.0f) {
    buildPartnerAvoidCapsules(j, posScale, bodyScale, out, surf, entScale);
    const float S = (entScale > 0.25f) ? entScale : 1.0f;
    const int   seg[4][2] = {{SLOT_L_UPPERARM, SLOT_L_FOREARM}, {SLOT_R_UPPERARM, SLOT_R_FOREARM},
                             {SLOT_L_FOREARM, SLOT_L_HAND},     {SLOT_R_FOREARM, SLOT_R_HAND}};
    const float rad[4]    = {0.060f, 0.060f, 0.045f, 0.045f};
    const int   sIdx[4]   = {6, 7, 8, 9};
    for (int i = 0; i < 4; ++i) {
        AvoidCapsule& c = out[kAvoidCapsPerPartner + i];
        for (int d = 0; d < 3; ++d) { c.a[d] = j[seg[i][0]][d] * posScale; c.b[d] = j[seg[i][1]][d] * posScale; }
        float r = rad[i] * bodyScale;
        if (surf && surf->segs[sIdx[i]].valid) {
            const int fam = bodysurf::kSegToFam[sIdx[i]];
            if (fam >= 0) r = std::clamp(surf->segs[sIdx[i]].c[0], bodysurf::kFamClamp[fam][0], bodysurf::kFamClamp[fam][1]) * S;
        }
        c.r = r;
    }
}

inline std::atomic<uint32_t> g_legAvoidCalls{0}, g_legAvoidPen{0}, g_legAvoidHits{0};
inline std::atomic<int>      g_legAvoidMaxPenMm{0}, g_legAvoidMaxExcessMm{0}, g_legAvoidMaxPushMm{0};
// Windowed foot contact (windowFootContact): solves that measured it, and the largest weight it added (percent)
inline std::atomic<uint32_t> g_legContactWin{0};
inline std::atomic<int>      g_legContactMaxGainPct{0};
inline void atomicMax(std::atomic<int>& a, int v) {
    int cur = a.load(std::memory_order_relaxed);
    while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

inline void addLegAvoid(const float sky[kContactJointCount][3], const float gta[kContactJointCount][3], float k,
                        float myBodySc, int side, const AvoidCapsule capsS[kLegAvoidCaps],
                        const AvoidCapsule capsG[kLegAvoidCaps], FootGoal& f,
                        const bodysurf::Rig* mySurf = nullptr, float myEntSc = 1.0f) {
    const int   jTh = side ? SLOT_R_THIGH : SLOT_L_THIGH;
    const int   cSeg = side ? 15 : 14;
    const float S = (myEntSc > 0.25f) ? myEntSc : 1.0f;
    float rLeg = 0.055f * myBodySc;
    if (mySurf && mySurf->segs[cSeg].valid) {
        rLeg = std::clamp(mySurf->segs[cSeg].c[0], bodysurf::kFamClamp[9][0], bodysurf::kFamClamp[9][1]) * S;
    }
    float kneeS[3], ankS[3];
    for (int c = 0; c < 3; ++c) { kneeS[c] = sky[jTh + 1][c] * k; ankS[c] = sky[jTh + 2][c] * k; }
    for (int ci = 0; ci < kLegAvoidCaps; ++ci) {
        float sG = 0.0f, tG = 0.0f, c1G[3], c2G[3];
        const float dG   = math::segSegClosest(gta[jTh + 1], gta[jTh + 2], capsG[ci].a, capsG[ci].b, sG, tG, c1G, c2G);
        const float penG = (rLeg + capsG[ci].r) - dG;
        g_legAvoidCalls.fetch_add(1u, std::memory_order_relaxed);
        if (penG <= 0.002f) continue;
        g_legAvoidPen.fetch_add(1u, std::memory_order_relaxed);
        atomicMax(g_legAvoidMaxPenMm, static_cast<int>(penG * 1000.0f));
        float sS = 0.0f, tS = 0.0f, c1S[3], c2S[3];
        const float dS   = math::segSegClosest(kneeS, ankS, capsS[ci].a, capsS[ci].b, sS, tS, c1S, c2S);
        const float penS = std::max(0.0f, (rLeg + capsS[ci].r) - dS);
        const float excess = penG - penS;
        atomicMax(g_legAvoidMaxExcessMm, static_cast<int>(excess * 1000.0f));
        float dir[3], mag = 0.0f;
        if (excess <= 0.002f || !computeCapsuleAvoidPush(c1G, c2G, dG, c1S, c2S, excess, dir, mag)) continue;
        g_legAvoidHits.fetch_add(1u, std::memory_order_relaxed);
        atomicMax(g_legAvoidMaxPushMm, static_cast<int>(mag * 1000.0f));
        // The ankle carries the calf: a contact near the knee needs a larger ankle move (lever), capped.
        const float lever = std::min(2.0f, 1.0f / std::max(0.5f, sG));
        for (int c = 0; c < 3; ++c) f.avoid[c] += dir[c] * mag * lever;
        f.avoidW = std::max(f.avoidW, math::smoothstep(0.002f, 0.02f, excess));
    }
}

// Contact point of a sole between "under the ankle" and "under the toe joint". toeMix < 0: the lower one wins
// (smoothly) and the mix is returned, so that the GTA foot can be measured at the same spot.
inline float solePoint(const float ankle[3], const float toe[3], const float qFoot[4], float ankleH, float toeH,
                       float toeMix, float out[3]) {
    const float dA[3] = {0.0f, 0.0f, -ankleH}, dT[3] = {0.0f, 0.0f, -toeH};
    float a[3], t[3];
    math::qrot(qFoot, dA, a);
    math::qrot(qFoot, dT, t);
    for (int k = 0; k < 3; ++k) { a[k] += ankle[k]; t[k] += toe[k]; }
    if (toeMix < 0.0f) toeMix = math::smoothstep(-0.04f, 0.04f, a[2] - t[2]);
    for (int k = 0; k < 3; ++k) out[k] = a[k] + toeMix * (t[k] - a[k]);
    return toeMix;
}

// Source speed (m/s) of both soles in one clip. Read from the clip itself, so a crossfade cannot fake motion, and
// never across the loop seam, where a clip that does not close perfectly would look like a moving foot.
__declspec(noinline) inline void clipSoleSpeed(const OAnimClip& clip, float t, bool loop, float sc, float out[2]) {
    const float dur = clip.duration();
    const float t0 = std::max(0.0f, t - 0.14f), t1 = std::min(dur - 1e-3f, t + 0.14f);
    if (!(t1 - t0 > 0.01f)) { out[0] = out[1] = 0.0f; return; }  // single-frame clip: a still pose
    float p[2][2][3];
    for (int i = 0; i < 2; ++i) {
        ContactPose pose{};
        clip.sampleInto(i ? t1 : t0, pose, loop);
        const float idYaw[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        for (int side = 0; side < 2; ++side) {
            const int th = side ? SLOT_R_THIGH : SLOT_L_THIGH;
            float j[3] = {pose.rootPos[0], pose.rootPos[1], pose.rootPos[2]}, ankle[3] = {}, q[4] = {}, r[3];
            for (int s = th; s < th + 4; ++s) {  // thigh, calf, foot, toe joints
                if (s == th + 3) std::memcpy(ankle, j, 12);
                slotQuat(pose, idYaw, (s == th) ? static_cast<int>(SLOT_PELVIS) : s - 1, q);
                math::qrot(q, kSkyRestOff[s], r);
                for (int k = 0; k < 3; ++k) j[k] += r[k];
            }
            solePoint(ankle, j, q, kSkyAnkleH, 0.0f, 0.5f, p[i][side]);  // q = foot orientation now
        }
    }
    for (int side = 0; side < 2; ++side) {
        const float d[3] = {p[1][side][0] - p[0][side][0], p[1][side][1] - p[0][side][1], p[1][side][2] - p[0][side][2]};
        out[side] = sc * math::vlen(d) / (t1 - t0);
    }
}

inline void footStillness(const ActorPoseSlot& a, double nowSec, bool prev, float out[2]) {
    const float sc = (a.actorScale > 0.25f) ? a.actorScale : 1.0f;
    float v[2];
    if (prev && a.prevClip) clipSoleSpeed(*a.prevClip, a.prevClipTime, a.prevClip->isLooping(), sc, v);
    else                    clipSoleSpeed(*a.clip, evalActorClipTime(a, nowSec), a.looping, sc, v);
    for (int s = 0; s < 2; ++s) out[s] = 1.0f - math::smoothstep(0.25f, 1.00f, v[s]);
}

inline void addFootTargets(const float sky[kContactJointCount][3], const float gta[kContactJointCount][3], float k, FootGoal& f) {
    for (int si = 0; si < kPartnerSegCount; ++si) {
        if (si >= 6 && si <= 11) continue;
        const ContactSegDef& seg = kPartnerSegs[si];
        float cp[3], t = 0.0f;
        math::closestPointOnSegment(f.srcSole, sky[seg.jA], sky[seg.jB], cp, t);
        const float d[3] = {f.srcSole[0] - cp[0], f.srcSole[1] - cp[1], f.srcSole[2] - cp[2]};
        const float clr  = std::max(0.0f, math::vlen(d) - seg.rFlesh);
        const float w    = std::exp(-clr / 0.02f) + 1e-12f;
        for (int i = 0; i < 3; ++i) {
            f.sum[i] += w * (gta[seg.jA][i] + t * (gta[seg.jB][i] - gta[seg.jA][i]) + k * d[i]);
        }
        f.wSum += w;
        f.gap = std::min(f.gap, clr);
    }
}

// Two-bone solve: limb end to `goal`. The middle joint stays in its plane and only bends the natural way round
// (`hingeAxis` = axis of positive flexion). Writes scene-space rotations for the upper and lower bone.
inline void solveLimb(const float hip[3], const float knee[3], const float ankle[3], const float goal[3],
                      const float hingeAxis[3], float w, float maxUpper, float maxLower, float qThigh[4], float qCalf[4]) {
    float u1[3], u2[3], tv[3];
    for (int k = 0; k < 3; ++k) { u1[k] = knee[k] - hip[k]; u2[k] = ankle[k] - knee[k]; tv[k] = goal[k] - hip[k]; }
    const float l1 = math::vlen(u1), l2 = math::vlen(u2), raw = math::vlen(tv);
    if (!(l1 > 0.1f && l2 > 0.1f && raw > 0.05f)) return;
    const float L = l1 + l2, soft = 0.975f * L, hard = 0.998f * L;
    float d = raw;
    if (d > soft) d = soft + (hard - soft) * (1.0f - std::exp(-(d - soft) / (hard - soft)));
    d = std::max(d, std::sqrt(l1 * l1 + l2 * l2 - 1.80f * l1 * l2));  // knee flexion <= ~154 deg

    for (int k = 0; k < 3; ++k) { u1[k] /= l1; u2[k] /= l2; }
    float c[3], h[3], n[3], side[3], v2[3], nv[3];
    math::vcross(u1, u2, c);
    const float ha = math::vdot(hingeAxis, u1);
    for (int k = 0; k < 3; ++k) h[k] = hingeAxis[k] - ha * u1[k];
    if (!math::vnorm(h)) return;
    const float s  = math::smoothstep(0.05f, 0.25f, math::vdot(c, h));  // nearly straight: fall back to the hinge
    const float cl = std::max(1e-6f, math::vlen(c));
    for (int k = 0; k < 3; ++k) n[k] = h[k] * (1.0f - s) + c[k] / cl * s;
    if (!math::vnorm(n)) return;
    math::vcross(n, u1, side);
    const float cosF = std::clamp((d * d - l1 * l1 - l2 * l2) / (2.0f * l1 * l2), -1.0f, 1.0f);
    const float sinF = std::sqrt(std::max(0.0f, 1.0f - cosF * cosF));
    for (int k = 0; k < 3; ++k) { v2[k] = cosF * u1[k] + sinF * side[k]; nv[k] = l1 * u1[k] + l2 * v2[k]; }
    if (!math::vnorm(nv) || !math::vnorm(tv)) return;

    float qBend[4], qSwing[4], qC[4];
    math::shortestArcQuat(u2, v2, qBend);
    math::shortestArcQuat(nv, tv, qSwing);
    math::qmul(qSwing, qBend, qC);
    qmath::normalize(qC);
    w *= std::min(1.0f, maxUpper / std::max(1e-4f, quatAngle(qSwing)));
    w *= std::min(1.0f, maxLower / std::max(1e-4f, quatAngle(qC)));
    const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    qmath::slerp(idQ, qSwing, w, qThigh);
    qmath::slerp(idQ, qC, w, qCalf);
}

// Scene-space rotation -> actor character space; anything non-finite becomes "no correction".
inline void toLocal(const float qYaw[4], const float qScene[4], float out[4]) {
    const float inv[4] = {-qYaw[0], -qYaw[1], -qYaw[2], qYaw[3]};
    float t[4];
    math::qmul(inv, qScene, t);
    math::qmul(t, qYaw, out);
    qmath::normalize(out);  // non-finite input -> identity
}

}  // namespace bodyik

namespace bodyik {

// Progress of a running clip crossfade, 1 when there is none (same window as sampleActorPoseInto).
inline float crossfadeAlpha(const ActorPoseSlot& a, double nowSec) {
    if (!a.prevClip || !(a.fadeDurationSec > 1e-4f)) return 1.0f;
    const float x = static_cast<float>(nowSec - a.fadeStartQpcSec) / a.fadeDurationSec;
    return (x >= 0.0f && x < 1.0f) ? x : 1.0f;
}

// Pose of the clip that fades in (prev = false) or out, not the mixture.
inline void samplePhase(const ActorPoseSlot& a, double nowSec, bool prev, ContactPose& pose) {
    if (prev && a.prevClip) a.prevClip->sampleInto(a.prevClipTime, pose, a.prevClip->isLooping());
    else                    a.clip->sampleInto(evalActorClipTime(a, nowSec), pose, a.looping);
}

// Source pose in the shared scene frame (same as solvePhase()).
inline void reconstructInScene(const ActorPoseSlot& a, const ContactPose& pose, float o[kContactJointCount][3]) {
    const float inv    = (a.sceneScale > 0.25f) ? (1.0f / a.sceneScale) : 1.0f;
    const float off[3] = {a.sceneLocalOff[0] * inv, a.sceneLocalOff[1] * inv, a.sceneLocalOff[2] * inv};
    const float piv[2] = {
        a.useEntityRootPos ? a.entityRootChar[0] * inv : 0.0f,
        a.useEntityRootPos ? a.entityRootChar[1] * inv : 0.0f,
    };
    reconstructSkyrimPose(pose, a.actorScale, off, a.sceneLocalYawRad, o, piv);
}

// Source clearance of a sole to partner B's body, measured as in addFootTargets().
inline float soleGap(const float sole[3], const float skyB[kContactJointCount][3]) {
    float gap = 1e9f;
    for (int si = 0; si < kPartnerSegCount; ++si) {
        if (si >= 6 && si <= 11) continue;
        const ContactSegDef& seg = kPartnerSegs[si];
        float cp[3], t = 0.0f;
        math::closestPointOnSegment(sole, skyB[seg.jA], skyB[seg.jB], cp, t);
        const float d[3] = {sole[0] - cp[0], sole[1] - cp[1], sole[2] - cp[2]};
        gap = std::min(gap, std::max(0.0f, math::vlen(d) - seg.rFlesh));
    }
    return gap;
}

inline float footContactWeight(float gap) { return 1.0f - math::smoothstep(0.015f, 0.08f, gap); }

// Contact of each foot with the partners, judged over a short stretch of the clips instead of the current frame. A
// partner who thrusts moves a few cm to and fro against a leg resting on him (e.g. a "Hge" scene: sole 3..9 cm off his chest
// every 0.4 s), so frame by frame the partner goal of that foot faded in and out with every stroke. Here: closest
// approach within +-kContactLocal steps of each point of a grid fixed in clip time, its contact weight averaged over
// +-kContactAvg steps. The grid does not slide with the clock and its outer points fade linearly, so the result is
// continuous and free of sampling shimmer. Incoming clips only (an outgoing clip is a still pose).
static constexpr float kContactStep  = 0.10f;  // clip seconds between grid points
static constexpr int   kContactLocal = 2;
static constexpr int   kContactAvg   = 2;
__declspec(noinline) inline void windowFootContact(const ActivePoseState* st, int actorIdx, double nowSec, float out[2]) {
    static constexpr int kSamples = 2 * (kContactLocal + kContactAvg) + 2;
    const ActorPoseSlot& me  = st->actors[actorIdx];
    const float          dur = me.clip->duration();
    float h = kContactStep;
    if (me.looping && dur > kContactStep) h = dur / std::round(dur / kContactStep);  // grid closes over the loop seam
    const float tMe = evalActorClipTime(me, nowSec);
    const float t0  = std::floor(tMe / h) * h;
    const float u   = std::clamp((tMe - t0) / h, 0.0f, 1.0f);
    const int   nActors = std::min(st->actorCount, kMaxActors);
    const float sc      = (me.actorScale > 0.25f) ? me.actorScale : 1.0f;
    float qYaw[4];
    yawQuat(me, qYaw);

    float gap[kSamples][2];
    for (int j = 0; j < kSamples; ++j) {
        const float tj = t0 + static_cast<float>(j - (kContactLocal + kContactAvg)) * h;
        ContactPose pose{};
        me.clip->sampleInto(tj, pose, me.looping);
        float sky[kContactJointCount][3], sole[2][3];
        reconstructInScene(me, pose, sky);
        for (int s = 0; s < 2; ++s) {
            const int jF = s ? SLOT_R_FOOT : SLOT_L_FOOT;
            float qFoot[4];
            slotQuat(pose, qYaw, jF, qFoot);
            solePoint(sky[jF], sky[jF + 1], qFoot, kSkyAnkleH * sc, 0.0f, -1.0f, sole[s]);
            gap[j][s] = 1e9f;
        }
        for (int pi = 0; pi < nActors; ++pi) {
            const ActorPoseSlot& a = st->actors[pi];
            if (pi == actorIdx || !a.active || !a.clip || !a.contactRig.valid) continue;
            ContactPose pp{};
            a.clip->sampleInto(tj + (evalActorClipTime(a, nowSec) - tMe), pp, a.looping);
            float skyP[kContactJointCount][3];
            reconstructInScene(a, pp, skyP);
            for (int s = 0; s < 2; ++s) gap[j][s] = std::min(gap[j][s], soleGap(sole[s], skyP));
        }
    }
    for (int s = 0; s < 2; ++s) {
        float sum = 0.0f;
        for (int c = 0; c <= 2 * kContactAvg + 1; ++c) {
            float g = 1e9f;
            for (int k = 0; k <= 2 * kContactLocal; ++k) g = std::min(g, gap[c + k][s]);
            const float wt = (c == 0) ? 1.0f - u : ((c == 2 * kContactAvg + 1) ? u : 1.0f);
            sum += wt * footContactWeight(g);
        }
        out[s] = sum / static_cast<float>(2 * kContactAvg + 1);
    }
}

// Corrections for one actor as if every actor played only its incoming (or only its outgoing) clip.
template <typename PoseT>
__declspec(noinline) inline void solvePhase(const ActivePoseState* st, int actorIdx, double nowSec, bool prev,
                                            const PoseT& myPose, bool headOn, bool legsOn, BodyIkDeltas& out) {
    out = BodyIkDeltas{};
    const ActorPoseSlot& me = st->actors[actorIdx];
    if (!me.active || !me.clip || !me.contactRig.valid) return;
    const ContactRigCache& rig = me.contactRig;
    const float S    = (me.entityScale > 0.25f) ? me.entityScale : 1.0f;
    const float mySc = (me.actorScale > 0.25f) ? me.actorScale : 1.0f;
    const float k    = me.sceneScale;  // source meters -> scene meters (shared by all actors)
    for (int n = 22; n < 30; ++n) legsOn = legsOn && rig.nodes[n].validBone;

    float sky[kContactJointCount][3], gta[kContactJointCount][3], qYaw[4];
    yawQuat(me, qYaw);
    auto reconstruct = [](const ActorPoseSlot& a, const auto& pose, float o[kContactJointCount][3]) {
        const float inv    = (a.sceneScale > 0.25f) ? (1.0f / a.sceneScale) : 1.0f;
        const float off[3] = {a.sceneLocalOff[0] * inv, a.sceneLocalOff[1] * inv, a.sceneLocalOff[2] * inv};
        const float piv[2] = {
            a.useEntityRootPos ? a.entityRootChar[0] * inv : 0.0f,
            a.useEntityRootPos ? a.entityRootChar[1] * inv : 0.0f,
        };
        reconstructSkyrimPose(pose, a.actorScale, off, a.sceneLocalYawRad, o, piv);
    };
    reconstruct(me, myPose, sky);
    evalGtaContactFK(me, myPose, gta);

    HeadChain myHead, ptHead;
    MouthGoal myGoal, ptGoal;
    float     myMouthSky[3] = {}, ptGain = 0.0f;
    if (headOn) {
        buildHeadChain(me, myPose, gta, myHead);
        skyMouth(me, myPose, sky, myMouthSky);
        headOn = myHead.n > 0;
    }

    FootGoal foot[2];
    float    still[2] = {}, floorZ = 1e9f;
    if (legsOn) {
        footStillness(me, nowSec, prev, still);
        for (int s = 0; s < 2; ++s) {
            const int jF = s ? SLOT_R_FOOT : SLOT_L_FOOT, nTh = s ? 26 : 22;
            float drop[3] = {}, qFoot[4];  // bind height steps thigh -> calf -> ankle -> toe
            for (int i = 0; i < 3; ++i) {
                float o[3], c[3];
                math::qrot(rig.nodes[nTh + i].qEffBindObj, rig.nodes[nTh + i + 1].defT, o);
                math::qrot(me.qBasisInv, o, c);
                drop[i] = c[2];
            }
            const float ankleH = std::clamp(me.hipToSole + drop[0] + drop[1], 0.04f, 0.20f);
            const float toeH   = std::clamp(ankleH + drop[2], 0.0f, 0.10f);
            slotQuat(myPose, qYaw, jF, qFoot);
            const float mix = solePoint(sky[jF], sky[jF + 1], qFoot, kSkyAnkleH * mySc, 0.0f, -1.0f, foot[s].srcSole);
            solePoint(gta[jF], gta[jF + 1], qFoot, ankleH * S, toeH * S, mix, foot[s].gtaSole);
            const float zAxis[3] = {0.0f, 0.0f, 1.0f};
            float up[3];
            math::qrot(qFoot, zAxis, up);
            foot[s].level = math::smoothstep(0.75f, 0.92f, up[2]);
            floorZ = std::min(floorZ, foot[s].srcSole[2]);
        }
    }

    // All partners, one at a time through a single set of buffers
    const int nActors  = std::min(st->actorCount, kMaxActors);
    float     bestHead = 0.0f, nextHead = 0.0f;
    for (int pi = 0; pi < nActors; ++pi) {
        const ActorPoseSlot& a = st->actors[pi];
        if (pi == actorIdx || !a.active || !a.clip || !a.contactRig.valid) continue;
        ContactPose pose{};
        samplePhase(a, nowSec, prev, pose);
        float skyP[kContactJointCount][3], gtaP[kContactJointCount][3];
        reconstruct(a, pose, skyP);
        evalGtaContactFK(a, pose, gtaP);
        if (headOn) {
            HeadChain ch;
            float     mouthP[3];
            buildHeadChain(a, pose, gtaP, ch);
            skyMouth(a, pose, skyP, mouthP);
            const float before = myGoal.wPartnerHead;
            addMouthTargets(myMouthSky, skyP, mouthP, gtaP, ch, k, myGoal);
            const float onHead = myGoal.wPartnerHead - before;
            if (ch.n == 0 || onHead <= bestHead) {
                nextHead = std::max(nextHead, onHead);
            } else {
                nextHead = bestHead;
                bestHead = onHead;
                ptHead   = ch;
                ptGoal   = MouthGoal{};
                addMouthTargets(mouthP, sky, myMouthSky, gta, myHead, k, ptGoal);
                ptGain   = mouthActionGain(a.facial, nowSec);
            }
        }
        if (legsOn) {
            AvoidCapsule capsS[kLegAvoidCaps], capsG[kLegAvoidCaps];
            const float bodyScP = k * ((a.actorScale > 0.25f) ? a.actorScale : 1.0f) * ((a.alignScale > 0.25f) ? a.alignScale : 1.0f);
            buildLegAvoidCapsules(skyP, k, bodyScP, capsS);
            buildLegAvoidCapsules(gtaP, 1.0f, bodyScP, capsG, &a.contactRig.surface, a.entityScale);
            const float myBodySc = k * mySc * ((me.alignScale > 0.25f) ? me.alignScale : 1.0f);
            for (int s = 0; s < 2; ++s) {
                addLegAvoid(sky, gta, k, myBodySc, s, capsS, capsG, foot[s], &me.contactRig.surface, me.entityScale);
                addFootTargets(skyP, gtaP, k, foot[s]);
                floorZ = std::min(floorZ, skyP[s ? SLOT_R_TOE0 : SLOT_L_TOE0][2]);
            }
        }
    }

    if (headOn && myGoal.wSum > 0.0f) {
        const float gain = mouthActionGain(me.facial, nowSec);
        float       w    = mouthWeight(myGoal, gain);
        if (w > 1e-3f) {
            // Between two equally close heads there is no pair to solve: fade to "each partner comes half way"
            const float lead = (bestHead > 0.0f) ? 1.0f - nextHead / bestHead : 0.0f;
            w = solveHeads(myHead, myGoal, w, lead, gain, ptHead, ptGoal, (ptHead.n > 0) ? mouthWeight(ptGoal, ptGain) : 0.0f, ptGain);
            const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            for (int i = 0; i < 3; ++i) {
                const float rv[3] = {myHead.rv[i][0] * w, myHead.rv[i][1] * w, myHead.rv[i][2] * w};
                float q[4];
                turned(rv, idQ, q);
                toLocal(qYaw, q, out.q[BodyIkDeltas::kSpine2 + i]);
            }
        }
    }

    if (legsOn) {
        // Surfaces a foot can stand on: the scene origin plane and, when the clip was authored on furniture, the real
        // floor below it (the lowest feet). A foot that merely dangles is the lowest one too, so below the origin only
        // a level sole or bed height counts. Feet held in the air are never corrected.
        float winC[2] = {-1.0f, -1.0f};  // windowed contact weight per foot, < 0 = not measured
        if (!prev && std::min(foot[0].gap, foot[1].gap) < 0.30f) {
            windowFootContact(st, actorIdx, nowSec, winC);
            g_legContactWin.fetch_add(1u, std::memory_order_relaxed);
        }
        for (int s = 0; s < 2; ++s) {
            const int   jTh = s ? SLOT_R_THIGH : SLOT_L_THIGH;
            FootGoal&   f   = foot[s];
            const float z   = f.srcSole[2];
            const float onFloor = (floorZ < 0.0f) ? (1.0f - math::smoothstep(0.03f, 0.22f, z - floorZ)) *
                                                        std::max(f.level, math::smoothstep(0.42f, 0.52f, -z)) : 0.0f;
            const float wG  = still[s] * std::max(1.0f - math::smoothstep(0.03f, 0.22f, std::fabs(z)), onFloor);
            // Partner contact: windowed for feet that are not planted (planted feet keep the frame's own value); it
            // fades back to the frame's value from 0.20 to 0.30 m, where the window is no longer measured.
            float wC = footContactWeight(f.gap);
            if (winC[s] >= 0.0f) {
                const float wWin = winC[s] + (wC - winC[s]) * math::smoothstep(0.20f, 0.30f, f.gap);
                const float was  = wC;
                wC += (wWin - wC) * (1.0f - wG);
                atomicMax(g_legContactMaxGainPct, static_cast<int>((wC - was) * 100.0f));
            }
            const float wP  = (f.wSum > 0.0f) ? wC * (1.0f - 0.9f * wG) : 0.0f;
            const float w0  = 1.0f - (1.0f - wG) * (1.0f - wP);
            // Leg in a partner: only for feet that are not planted, so grounding is untouched.
            float av[3] = {f.avoid[0], f.avoid[1], f.avoid[2]};
            clampVec(av, 0.15f);
            const float wA  = f.avoidW * (1.0f - wG);
            const float w   = 1.0f - (1.0f - w0) * (1.0f - wA);
            if (w < 1e-3f) continue;
            float goal[3];
            for (int c = 0; c < 3; ++c) {
                float base = gta[jTh + 2][c];
                if (w0 >= 1e-3f) {
                    // Planted: same place relative to the own hips (the hip centre is exact in the retarget) as in the source
                    const float tG = gta[SLOT_PELVIS][c] + k * me.alignScale * (f.srcSole[c] - sky[SLOT_PELVIS][c]);
                    const float tP = (wP > 0.0f) ? f.sum[c] / f.wSum : tG;
                    base = gta[jTh + 2][c] + (wG * tG + wP * tP) / (wG + wP) - f.gtaSole[c];
                }
                // The goal is reached with weight w: scale both parts so that the reached offset is
                // w0 * (planted / partner goal) + wA * av. An unscaled base made a faint partner contact (w0 ~ 0.01)
                // next to a strong avoid (w ~ 1) jump to the full partner goal: the leg latched onto the partner and
                // let go on every thrust (15 cm per frame in the same scene). wA = 0 leaves the goal exactly as before.
                goal[c] = gta[jTh + 2][c] + ((base - gta[jTh + 2][c]) * w0 + av[c] * wA) / w;
            }
            const float axis[3] = {-1.0f, 0.0f, 0.0f};  // flexion axis of a hanging thigh
            float qTh[4], hinge[3], qT[4] = {0.0f, 0.0f, 0.0f, 1.0f}, qC[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            slotQuat(myPose, qYaw, jTh, qTh);
            math::qrot(qTh, axis, hinge);
            solveLimb(gta[jTh], gta[jTh + 1], gta[jTh + 2], goal, hinge, w, kThighMax, kCalfMax, qT, qC);
            toLocal(qYaw, qT, out.q[BodyIkDeltas::kLThigh + s]);
            toLocal(qYaw, qC, out.q[BodyIkDeltas::kLCalf + s]);
        }
    }
}

// A crossfade mixes two poses that each keep their contacts, while the mixture may sweep a mouth or a foot past
// anything: solve both ends and mix the corrections.
__declspec(noinline) inline void solveCrossfade(const ActivePoseState* st, int actorIdx, double nowSec, float alpha,
                                                bool headOn, bool legsOn, BodyIkDeltas& out) {
    BodyIkDeltas end[2];
    for (int i = 0; i < 2; ++i) {
        ContactPose pose{};
        samplePhase(st->actors[actorIdx], nowSec, i == 0, pose);
        solvePhase(st, actorIdx, nowSec, i == 0, pose, headOn, legsOn, end[i]);
    }
    for (int k = 0; k < BodyIkDeltas::kCount; ++k) qmath::slerp(end[0].q[k], end[1].q[k], alpha, out.q[k]);
}

}  // namespace bodyik

template <typename PoseT>
inline void solveActorBodyIK(const ActivePoseState* st, int actorIdx, double nowSec, const PoseT& myPose, bool headOn,
                             bool legsOn, BodyIkDeltas& out) {
    out = BodyIkDeltas{};
    const ActorPoseSlot& me = st->actors[actorIdx];
    if (!me.active || !me.clip || !me.contactRig.valid) return;
    float alpha = bodyik::crossfadeAlpha(me, nowSec);
    for (int i = 0; i < std::min(st->actorCount, kMaxActors); ++i) {
        const ActorPoseSlot& a = st->actors[i];
        if (a.active && a.clip) alpha = std::min(alpha, bodyik::crossfadeAlpha(a, nowSec));
    }
    if (alpha < 1.0f) bodyik::solveCrossfade(st, actorIdx, nowSec, alpha, headOn, legsOn, out);
    else              bodyik::solvePhase(st, actorIdx, nowSec, false, myPose, headOn, legsOn, out);
}

// ---------------------------------------------------------------------------------------------------------------
//  Arms: keep the hands where the contact IK put them
// ---------------------------------------------------------------------------------------------------------------
struct HandShift {
    float shift[2][3] = {};  // wrist shift relative to the (moved) shoulder, character space
    float uarm[2][3]  = {};  // retargeted arm bone vectors before any IK, character space
    float farm[2][3]  = {};
    float hinge[2][3] = {};  // natural elbow flexion axis
};

namespace bodyik {

// Segments the baked contact tracks name for a hand; they outrank the distance guess, as in the hand contact IK.
struct BakedHands {
    static constexpr int kMax = 3;
    int   n[2]          = {};
    int   actor[2][kMax] = {};
    int   seg[2][kMax]   = {};
    float w[2][kMax]     = {};
};
inline void gatherBakedHands([[maybe_unused]] const ActivePoseState& st, [[maybe_unused]] int actorIdx,
                             [[maybe_unused]] double nowSec, [[maybe_unused]] BakedHands& out) {
#if __has_include("contact_tracks.h")
    const ActorPoseSlot& me = st.actors[actorIdx];
    if (!g_useContactTracks.load(std::memory_order_relaxed) || (!me.contactTrack && !me.prevContactTrack)) return;
    static_assert(contacts::kMaxHandTargets <= BakedHands::kMax);
    const float clipSec = evalActorClipTime(me, nowSec);
    for (int h = 0; h < 2; ++h) {
        contacts::HandTarget ht[contacts::kMaxHandTargets];
        out.n[h] = contacts::gatherHandTargets(st, actorIdx, std::min(st.actorCount, kMaxActors), h, nowSec, clipSec, ht);
        for (int i = 0; i < out.n[h]; ++i) {
            out.actor[h][i] = ht[i].actorIdx;
            out.seg[h][i]   = ht[i].segment;
            out.w[h][i]     = ht[i].w;
        }
    }
#endif
}

struct HandAnchor {
    float palm[3] = {};    // source palm
    float sum[3]  = {};    // weighted displacement of the surfaces it rests on
    float wSum    = 0.0f;
    float gap     = 1e9f;
    float baked[3] = {};   // same for the baked contacts
    float wBaked   = 0.0f;
    void add(float clr, const float disp[3]) {
        const float w = std::exp(-clr / 0.02f) + 1e-12f;
        for (int k = 0; k < 3; ++k) sum[k] += w * disp[k];
        wSum += w;
        gap = std::min(gap, clr);
    }
};

inline void addHandAnchors(const float sky[kContactJointCount][3], const float g0[kContactJointCount][3],
                           const float g1[kContactJointCount][3], int actorIdx, bool own, const BakedHands& baked,
                           HandAnchor hands[2]) {
    for (int si = 0; si < kPartnerSegCount; ++si) {
        const ContactSegDef& seg = kPartnerSegs[si];
        for (int h = 0; h < 2; ++h) {
            float cp[3], disp[3], t = 0.0f;
            math::closestPointOnSegment(hands[h].palm, sky[seg.jA], sky[seg.jB], cp, t);
            const float d[3] = {hands[h].palm[0] - cp[0], hands[h].palm[1] - cp[1], hands[h].palm[2] - cp[2]};
            for (int k = 0; k < 3; ++k) {
                const float dA = g1[seg.jA][k] - g0[seg.jA][k], dB = g1[seg.jB][k] - g0[seg.jB][k];
                disp[k] = dA + t * (dB - dA);
            }
            for (int i = 0; i < baked.n[h]; ++i) {
                if (baked.actor[h][i] != actorIdx || baked.seg[h][i] != si) continue;
                for (int k = 0; k < 3; ++k) hands[h].baked[k] += baked.w[h][i] * disp[k];
                hands[h].wBaked += baked.w[h][i];
            }
            if (!own || !(si == 1 || (si >= 6 && si <= 11))) hands[h].add(std::max(0.0f, math::vlen(d) - seg.rFlesh), disp);
        }
    }
}

// Arm bones of the (possibly crossfaded) pose as it is retargeted without any IK.
template <typename PoseT>
__declspec(noinline) inline void measureArms(const ActorPoseSlot& a, const PoseT& pose, HandShift& out) {
    float g[kContactJointCount][3], qInv[4];
    evalGtaContactFK(a, pose, g);
    yawQuat(a, qInv);
    qInv[2] = -qInv[2];
    for (int h = 0; h < 2; ++h) {
        const int jU = h ? SLOT_R_UPPERARM : SLOT_L_UPPERARM;
        float u[3], f[3];
        for (int k = 0; k < 3; ++k) {
            u[k] = g[jU + 1][k] - g[jU][k];
            f[k] = g[jU + 2][k] - g[jU + 1][k];
        }
        math::qrot(qInv, u, out.uarm[h]);
        math::qrot(qInv, f, out.farm[h]);
        const float x[3] = {1.0f, 0.0f, 0.0f};
        math::qrot(pose.hasSlot[jU] ? pose.qDelta[jU] : pose.rootRotDelta, x, out.hinge[h]);
    }
}

// Rebuilds one actor before/after its correction and collects what its body parts do to the hands.
__declspec(noinline) inline void collectHandAnchors(const ActorPoseSlot& a, int actorIdx, const ContactPose& pose, const BodyIkDeltas& d,
                                                    bool own, const BakedHands& baked, HandAnchor hands[2], float shoulder[2][3]) {
    float sky[kContactJointCount][3], g0[kContactJointCount][3], g1[kContactJointCount][3];
    const float inv    = (a.sceneScale > 0.25f) ? (1.0f / a.sceneScale) : 1.0f;
    const float off[3] = {a.sceneLocalOff[0] * inv, a.sceneLocalOff[1] * inv, a.sceneLocalOff[2] * inv};
    reconstructSkyrimPose(pose, a.actorScale, off, a.sceneLocalYawRad, sky);
    evalGtaContactFK(a, pose, g0);
    {
        ContactPose moved = pose;
        d.applyTo(moved);
        evalGtaContactFK(a, moved, g1);
    }
    if (own) {
        for (int h = 0; h < 2; ++h) {
            const int jU = h ? SLOT_R_UPPERARM : SLOT_L_UPPERARM;
            std::memcpy(hands[h].palm, sky[h ? CJOINT_R_PALM : CJOINT_L_PALM], 12);
            for (int k = 0; k < 3; ++k) shoulder[h][k] = g1[jU][k] - g0[jU][k];
            const float still[3] = {0.0f, 0.0f, 0.0f};
            hands[h].add(std::max(0.0f, std::fabs(hands[h].palm[2]) - 0.05f), still);  // resting on the scene floor / mattress
        }
    }
    addHandAnchors(sky, g0, g1, actorIdx, own, baked, hands);
}

}  // namespace bodyik

// Lock-free 4 ms cache, same scheme as ContactIkCache: the skeleton passes of one frame share one solve.
template <typename T>
struct alignas(64) BodyIkCache {
    std::atomic<uint32_t> seq{0};
    uint32_t              publishGen = 0;
    uint64_t              timeBucket = 0;
    const OAnimClip*      myClip     = nullptr;
    uint32_t              mode       = 0;
    T                     data;

    bool get(uint32_t gen, uint64_t bucket, const OAnimClip* clip, uint32_t m, T& out) const {
        const uint32_t s = seq.load(std::memory_order_acquire);
        if (s == 0u || (s & 1u) != 0u || publishGen != gen || timeBucket != bucket || myClip != clip || mode != m) return false;
        const T tmp = data;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (seq.load(std::memory_order_relaxed) != s) return false;
        out = tmp;
        return true;
    }
    void put(uint32_t gen, uint64_t bucket, const OAnimClip* clip, uint32_t m, const T& in) {
        uint32_t exp = seq.load(std::memory_order_relaxed);
        if ((exp & 1u) != 0u ||
            !seq.compare_exchange_strong(exp, exp + 1u, std::memory_order_acquire, std::memory_order_relaxed)) {
            return;
        }
        std::atomic_thread_fence(std::memory_order_release);
        publishGen = gen;
        timeBucket = bucket;
        myClip     = clip;
        mode       = m;
        data       = in;
        seq.store(exp + 2u, std::memory_order_release);
    }
};
inline BodyIkCache<BodyIkDeltas> g_bodyIkCache[kMaxActors];
inline BodyIkCache<HandShift>    g_handShiftCache[kMaxActors];

inline uint32_t bodyIkMode() {
    return (g_enableHeadIK.load(std::memory_order_relaxed) ? 1u : 0u) | (g_enableLegIK.load(std::memory_order_relaxed) ? 2u : 0u);
}
inline uint64_t bodyIkBucket(double nowSec) { return (nowSec >= 0.0) ? static_cast<uint64_t>(nowSec * 250.0) : 0ULL; }

template <typename PoseT>
inline void solveActorBodyIKCached(const ActivePoseState* st, int actorIdx, double nowSec, uint32_t mode, const PoseT& pose,
                                   BodyIkDeltas& out) {
    const OAnimClip* clip = st->actors[actorIdx].clip;
    if (g_bodyIkCache[actorIdx].get(st->publishGen, bodyIkBucket(nowSec), clip, mode, out)) return;
    solveActorBodyIK(st, actorIdx, nowSec, pose, (mode & 1u) != 0u, (mode & 2u) != 0u, out);
    g_bodyIkCache[actorIdx].put(st->publishGen, bodyIkBucket(nowSec), clip, mode, out);
}

namespace bodyik {

// How far my wrists must move against my shoulders so that the hands stay on what they touch in the source. During a
// crossfade each end is judged on its own (as in solveCrossfade).
__declspec(noinline) inline void solveHandShift(const ActivePoseState* st, int actorIdx, double nowSec, uint32_t mode, bool prev,
                                                const BodyIkDeltas& mine, HandShift& out) {
    const ActorPoseSlot& me = st->actors[actorIdx];
    HandAnchor  hands[2];
    float       shoulder[2][3];
    bool        any = mine.any();
    ContactPose pose{};
    samplePhase(me, nowSec, prev, pose);
    BakedHands baked;
    gatherBakedHands(*st, actorIdx, nowSec, baked);
    collectHandAnchors(me, actorIdx, pose, mine, true, baked, hands, shoulder);

    const int nActors = std::min(st->actorCount, kMaxActors);
    for (int i = 0; i < nActors; ++i) {
        const ActorPoseSlot& a = st->actors[i];
        if (i == actorIdx || !a.active || !a.clip || !a.contactRig.valid) continue;
        pose = ContactPose{};
        sampleActorContactPoseAt(a, nowSec, pose);
        BodyIkDeltas d;
        solveActorBodyIKCached(st, i, nowSec, mode, pose, d);
        any = any || d.any();
        if (prev || crossfadeAlpha(a, nowSec) < 1.0f) {
            pose = ContactPose{};
            samplePhase(a, nowSec, prev, pose);
        }
        collectHandAnchors(a, i, pose, d, false, baked, hands, shoulder);
    }
    if (!any) return;

    float qInv[4];
    yawQuat(me, qInv);
    qInv[2] = -qInv[2];
    for (int h = 0; h < 2; ++h) {
        const float w = 1.0f - math::smoothstep(0.045f, 0.14f, hands[h].gap);  // same reach as the hand contact IK
        const float b = std::min(1.0f, hands[h].wBaked), bInv = b / std::max(1e-6f, hands[h].wBaked);
        float       v[3];
        for (int k = 0; k < 3; ++k) {  // free hands follow the shoulder
            v[k] = (1.0f - b) * w * (hands[h].sum[k] / hands[h].wSum - shoulder[h][k]) + bInv * hands[h].baked[k] - b * shoulder[h][k];
        }
        clampVec(v, kMaxHandShift);
        if (std::isfinite(v[0] + v[1] + v[2])) math::qrot(qInv, v, out.shift[h]);
    }
}

}  // namespace bodyik

// Head/neck + leg pose-only entry point (runs BEFORE solveActorContactIK so hand targets, 7b avoidance, and 7c
// finger un-curling all operate directly on the exact final post-BodyIK head/chest/thigh/calf geometry!).
inline void applyBodyIKPoseOnly(const ActivePoseState* st, int actorIdx, double nowSec, SampledPose& pose) {
    const uint32_t mode = bodyIkMode();
    if (mode == 0u || !st || actorIdx < 0 || actorIdx >= std::min(st->actorCount, kMaxActors)) return;
    const ActorPoseSlot& me = st->actors[actorIdx];
    if (!me.active || !me.clip || !me.contactRig.valid) return;
    BodyIkDeltas d;
    solveActorBodyIKCached(st, actorIdx, nowSec, mode, pose, d);
    d.applyTo(pose);
}

// Entry point for applyPoseToActor(): corrects the sampled pose and re-aims the arms solved by the hand contact IK.
inline void applyBodyIK(const ActivePoseState* st, int actorIdx, double nowSec, SampledPose& pose,
                        float qIkUArm[2][4], float qIkFArm[2][4]) {
    const uint32_t mode = bodyIkMode();
    if (mode == 0u || !st || actorIdx < 0 || actorIdx >= std::min(st->actorCount, kMaxActors)) return;
    const ActorPoseSlot& me = st->actors[actorIdx];
    if (!me.active || !me.clip || !me.contactRig.valid) return;

    BodyIkDeltas d;
    HandShift    hs;
    solveActorBodyIKCached(st, actorIdx, nowSec, mode, pose, d);
    if (!g_handShiftCache[actorIdx].get(st->publishGen, bodyIkBucket(nowSec), me.clip, mode, hs)) {
        hs = HandShift{};
        bodyik::solveHandShift(st, actorIdx, nowSec, mode, false, d, hs);
        const float alpha = bodyik::crossfadeAlpha(me, nowSec);
        if (alpha < 1.0f) {
            HandShift was;
            bodyik::solveHandShift(st, actorIdx, nowSec, mode, true, d, was);
            for (int h = 0; h < 2; ++h) {
                for (int k = 0; k < 3; ++k) hs.shift[h][k] = was.shift[h][k] + alpha * (hs.shift[h][k] - was.shift[h][k]);
            }
        }
        bodyik::measureArms(me, pose, hs);
        g_handShiftCache[actorIdx].put(st->publishGen, bodyIkBucket(nowSec), me.clip, mode, hs);
    }
    d.applyTo(pose);

    for (int h = 0; h < 2; ++h) {
        const float dist = math::vlen(hs.shift[h]);
        if (dist < 1e-4f) continue;
        const float shoulder[3] = {0.0f, 0.0f, 0.0f};
        float elbow[3], f[3], wrist[3], goal[3], c[3], hinge[3], w = 1.0f;
        math::qrot(qIkUArm[h], hs.uarm[h], elbow);
        math::qrot(qIkFArm[h], hs.farm[h], f);
        for (int k = 0; k < 3; ++k) { wrist[k] = elbow[k] + f[k]; goal[k] = wrist[k] + hs.shift[h][k]; }
        // Keep the solved elbow plane; only a nearly straight arm needs the natural one
        math::qrot(qIkUArm[h], hs.hinge[h], hinge);
        math::vcross(elbow, f, c);
        const float sinF = math::vlen(c) / std::max(1e-6f, math::vlen(elbow) * math::vlen(f));
        if (math::vnorm(c)) {
            const float s = math::smoothstep(0.10f, 0.30f, sinF);
            w = std::max(s, math::smoothstep(-0.3f, 0.3f, math::vdot(c, hinge)));  // planes disagree: leave the arm alone
            for (int k = 0; k < 3; ++k) hinge[k] += s * (c[k] - hinge[k]);
        }
        float qU[4] = {0.0f, 0.0f, 0.0f, 1.0f}, qF[4] = {0.0f, 0.0f, 0.0f, 1.0f}, t[4];
        w *= math::smoothstep(0.0f, 0.01f, dist);  // solveLimb() also bends a straight arm a little: fade that in
        bodyik::solveLimb(shoulder, elbow, wrist, goal, hinge, w, 0.8f, 1.2f, qU, qF);
        math::qmul(qU, qIkUArm[h], t);
        qmath::normalize(t);
        std::memcpy(qIkUArm[h], t, 16);
        math::qmul(qF, qIkFArm[h], t);
        qmath::normalize(t);
        std::memcpy(qIkFArm[h], t, 16);
    }
}

}  // namespace ostim::skel
