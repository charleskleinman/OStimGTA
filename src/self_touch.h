// self_touch.h: puts the FINGERTIPS of a woman's own hand on her skin (groin and lower belly).
//
// The arm IK matches the knuckles to bones. For a hand on the own body that is not enough, because three things differ:
//   - Skyrim shows female hands at 0.852 size (skeleton_female.nif, "NPC L/R Hand" scale); the clips are full size;
//   - GTA fingers are longer;
//   - GTA's belly and pubis stand 3-4 cm further in front of the hip joints.
// Together the fingertips ended several cm under the skin. Here the Skyrim fingertips are rebuilt at their real size,
// moved by the local difference between both body surfaces, and the wrist and each finger aim at that.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "oanim.h"

namespace ostim::skel::selftouch {

inline std::atomic<bool> g_enabled{true};

static constexpr float kFemaleHandScale = 0.852f;
static constexpr float kTipFrac         = 0.9f;   // last phalanx length / the phalanx before it
static constexpr int   kPelvisMarks     = 12;
// The marks only give the skin at a few points: between CM and CF the GTA crotch bulges out ~1-1.5 cm past the
// straight line (Skyrim ~0.5), and the clips put the finger pads right on the skin. Keep the tips this far out.
static constexpr float kTipLift         = 0.010f;

struct Mark { const char* bone; float sky[3]; };
// GTA garment bones that lie on the skin and the same spot on the Skyrim female body (character space, metres).
static constexpr Mark kPelvis[kPelvisMarks] = {   // from the middle of the hip joints
    {"gm_l01_c_pelvis_cf", {+0.0000f, +0.0488f, -0.0251f}},
    {"gm_l01_c_pelvis_lf", {-0.0636f, +0.0540f, +0.0360f}},
    {"gm_l01_c_pelvis_rf", {+0.0636f, +0.0540f, +0.0360f}},
    {"gm_l01_c_pelvis_cm", {+0.0000f, +0.0157f, -0.0550f}},
    {"gm_l01_c_pelvis_cb", {+0.0000f, -0.0967f, -0.0123f}},
    {"gm_l01_c_spine0_cf", {+0.0000f, +0.0735f, +0.0733f}},
    {"gm_l01_c_spine0_lf", {-0.0623f, +0.0612f, +0.0928f}},
    {"gm_l01_c_spine0_rf", {+0.0623f, +0.0612f, +0.0928f}},
    {"gm_l01_c_pelvis_lb", {-0.1416f, -0.1621f, -0.0012f}},
    {"gm_l01_c_pelvis_rb", {+0.1416f, -0.1621f, -0.0012f}},
    {"gm_l01_c_pelvis_l",  {-0.1701f, -0.0174f, +0.0805f}},
    {"gm_l01_c_pelvis_r",  {+0.1701f, -0.0174f, +0.0805f}},
};

// Skyrim left hand at rest (full size): wrist -> first joint, and the two phalanges after it. Thumb .. little finger.
static constexpr float kSkyBase[5][3] = {
    {+0.0243f, +0.0392f, -0.0420f}, {+0.0000f, +0.0575f, -0.1113f}, {-0.0155f, +0.0306f, -0.1131f},
    {-0.0210f, +0.0038f, -0.1142f}, {-0.0194f, -0.0233f, -0.1126f},
};
static constexpr float kSkySeg[5][2][3] = {
    {{+0.0158f, +0.0191f, -0.0390f}, {+0.0055f, -0.0004f, -0.0402f}},
    {{-0.0067f, +0.0008f, -0.0344f}, {+0.0058f, -0.0047f, -0.0260f}},
    {{+0.0025f, -0.0020f, -0.0456f}, {+0.0131f, -0.0059f, -0.0245f}},
    {{+0.0060f, -0.0011f, -0.0377f}, {+0.0159f, -0.0030f, -0.0236f}},
    {{+0.0017f, +0.0011f, -0.0251f}, {+0.0157f, -0.0001f, -0.0201f}},
};

// GTA side, measured once per bound skeleton (character space, unscaled)
struct Rig {
    float base[2][5][3]     = {};
    float seg[2][5][2][3]   = {};
    float pelvis[kPelvisMarks][3]   = {};
    bool  pelvisOk = false, handOk[2] = {false, false};
};

// getPos(name, out): bind position of a bone in character space. align(side, v): hand rest alignment, character space.
template <typename GetPos, typename Align>
inline void buildRig(GetPos&& getPos, Align&& align, Rig& r) {
    r = Rig{};
    float th[2][3], hip[3];
    if (!getPos("skel_l_thigh", th[0]) || !getPos("skel_r_thigh", th[1])) return;
    for (int d = 0; d < 3; ++d) hip[d] = 0.5f * (th[0][d] + th[1][d]);
    auto offset = [&](const char* bone, const float from[3], float out[3]) {
        float p[3];
        if (!getPos(bone, p)) return false;
        for (int d = 0; d < 3; ++d) out[d] = p[d] - from[d];
        const float n = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        return std::isfinite(n) && n > 0.005f && n < 0.6f;
    };
    r.pelvisOk = true;
    for (int k = 0; k < kPelvisMarks; ++k) r.pelvisOk = offset(kPelvis[k].bone, hip, r.pelvis[k]) && r.pelvisOk;
    for (int s = 0; s < 2; ++s) {
        char nm[32];
        const char c = s == 0 ? 'l' : 'r';
        float wrist[3];
        std::snprintf(nm, sizeof(nm), "skel_%c_hand", c);
        bool ok = getPos(nm, wrist);
        for (int f = 0; f < 5 && ok; ++f) {
            float p[3][3], v[3];
            for (int j = 0; j < 3 && ok; ++j) {
                std::snprintf(nm, sizeof(nm), "skel_%c_finger%d%d", c, f, j + (f == 0 ? 0 : 1));
                ok = getPos(nm, p[j]);
            }
            if (!ok) break;
            for (int j = 0; j < 3; ++j) {
                const float* from = j == 0 ? wrist : p[j - 1];
                for (int d = 0; d < 3; ++d) v[d] = p[j][d] - from[d];
                align(s, v, j == 0 ? r.base[s][f] : r.seg[s][f][j - 1]);
            }
        }
        r.handOk[s] = ok;
    }
}

// One hand, one frame. Everything is in the actor's character axes, before the scene yaw.
struct Hand {
    bool  ok = false;
    float skyTip[5][3] = {};  // Skyrim fingertips from the Skyrim wrist (actor scale included)
    float gtaBase[5][3] = {}; // GTA first finger joints from the GTA wrist
    float gtaTip[5][3]  = {}; // GTA fingertips from the GTA wrist
    float target[5][3]  = {}; // where the tips belong, from the GTA hip middle (valid after aim())
};

// handScale: size of the Skyrim hand the clip was made with (female 0.852, male full size).
inline void prepareHand(const SampledPose& pose, const Rig& rig, int side, float actorScale, float entityScale, Hand& h,
                        float handScale = kFemaleHandScale) {
    h.ok = false;
    const uint32_t handSlot = side == 0 ? SLOT_L_HAND : SLOT_R_HAND;
    const uint32_t first    = side == 0 ? SLOT_L_THUMB0 : SLOT_R_THUMB0;
    if (!rig.handOk[side] || pose.hasSlot[handSlot] == 0) return;
    for (uint32_t s = first; s < first + 15; ++s) if (pose.hasSlot[s] == 0) return;
    const float mx = side == 0 ? 1.0f : -1.0f;
    auto add = [](const float q[4], const float v[3], float k, float io[3]) {
        float o[3];
        math::qrot(q, v, o);
        for (int d = 0; d < 3; ++d) io[d] += k * o[d];
    };
    const float ks = handScale * actorScale;
    for (int f = 0; f < 5; ++f) {
        const uint32_t s = first + 3 * f;
        const float* q[3] = {pose.qDelta[s], pose.qDelta[s + 1], pose.qDelta[s + 2]};
        const float b[3]  = {mx * kSkyBase[f][0], kSkyBase[f][1], kSkyBase[f][2]};
        const float v0[3] = {mx * kSkySeg[f][0][0], kSkySeg[f][0][1], kSkySeg[f][0][2]};
        const float v1[3] = {mx * kSkySeg[f][1][0], kSkySeg[f][1][1], kSkySeg[f][1][2]};
        for (int d = 0; d < 3; ++d) h.skyTip[f][d] = h.gtaBase[f][d] = 0.0f;
        add(pose.qDelta[handSlot], b, ks, h.skyTip[f]);
        add(q[0], v0, ks, h.skyTip[f]);
        add(q[1], v1, ks, h.skyTip[f]);
        add(q[2], v1, ks * kTipFrac, h.skyTip[f]);
        add(pose.qDelta[handSlot], rig.base[side][f], entityScale, h.gtaBase[f]);
        std::memcpy(h.gtaTip[f], h.gtaBase[f], 12);
        add(q[0], rig.seg[side][f][0], entityScale, h.gtaTip[f]);
        add(q[1], rig.seg[side][f][1], entityScale, h.gtaTip[f]);
        add(q[2], rig.seg[side][f][1], entityScale * kTipFrac, h.gtaTip[f]);
    }
    h.ok = true;
}

// skyWrist: Skyrim wrist from the hip middle, in scene size and character axes. sceneScale: the actor scale is already
// inside the poses; bodyScale = scene scale * actor scale. Fills h.target (from the GTA hip middle). Returns how far the
// marks can be trusted here: 1 at the groin and belly, 0 at the knee, the ribs or behind the body, where the ordinary
// contact IK stays in charge.
inline float aim(Hand& h, const Rig& r, const float qPelvis[4], const float skyWrist[3], float sceneScale,
                 float bodyScale, float entityScale) {
    float inv[4];
    math::qconj(qPelvis, inv);
    float nearest = 1.0f, forward = 0.0f;
    for (int f = 0; f < 5; ++f) {
        float p[3], l[3];
        for (int d = 0; d < 3; ++d) p[d] = skyWrist[d] + h.skyTip[f][d] * sceneScale;
        math::qrot(inv, p, l);
        forward += 0.2f * l[1];
        float move[3] = {0.0f, 0.0f, 0.0f}, out[3] = {0.0f, 0.0f, 0.0f}, sum = 0.0f;
        for (int k = 0; k < kPelvisMarks; ++k) {
            const Mark&  m = kPelvis[k];
            const float* g = r.pelvis[k];
            const float  s[3] = {m.sky[0] * bodyScale, m.sky[1] * bodyScale, m.sky[2] * bodyScale};
            float d2 = 4e-4f;  // 2 cm of smoothing
            for (int d = 0; d < 3; ++d) d2 += (l[d] - s[d]) * (l[d] - s[d]);
            nearest = std::min(nearest, d2);
            const float w = 1.0f / (d2 * d2);
            const float gl = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
            sum += w;
            for (int d = 0; d < 3; ++d) {
                move[d] += w * (g[d] * entityScale - s[d]);
                if (gl > 1e-4f) out[d] += w * g[d] / gl;  // outward = away from the hip middle
            }
        }
        const float ol   = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        const float lift = ol > 1e-6f ? kTipLift * entityScale / ol : 0.0f;
        for (int d = 0; d < 3; ++d) l[d] += move[d] / sum + lift * out[d];
        math::qrot(qPelvis, l, h.target[f]);
    }
    float wLoc[3];
    math::qrot(inv, skyWrist, wLoc);
    const float behindButtock = (1.0f - math::smoothstep(-0.09f, -0.03f, wLoc[1]))
                              * math::smoothstep(-0.13f, -0.07f, wLoc[2]);
    return (1.0f - math::smoothstep(0.10f, 0.17f, std::sqrt(nearest)))
         * math::smoothstep(-0.06f, -0.02f, forward)
         * (1.0f - behindButtock);
}

// Wrist that brings the four fingertips to their targets on average
inline void wristFromTips(const Hand& h, float outWrist[3]) {
    for (int d = 0; d < 3; ++d) {
        outWrist[d] = 0.0f;
        for (int f = 1; f < 5; ++f) outWrist[d] += 0.25f * (h.target[f][d] - h.gtaTip[f][d]);
    }
}

// Turns each finger at its first joint towards its target. wrist: final GTA wrist from the GTA hip middle.
inline void turnFingers(const Hand& h, const float wrist[3], float weight, float outQ[5][4]) {
    static constexpr float kMaxTurn = 40.0f * 3.14159265f / 180.0f;
    for (int f = 0; f < 5; ++f) {
        float have[3], want[3];
        for (int d = 0; d < 3; ++d) {
            have[d] = h.gtaTip[f][d] - h.gtaBase[f][d];
            want[d] = h.target[f][d] - wrist[d] - h.gtaBase[f][d];
        }
        const float len = math::vlen(want);
        if (len < 0.015f || math::vlen(have) < 0.015f) continue;
        float q[4];
        math::shortestArcQuat(have, want, q);
        const float ang = 2.0f * std::acos(std::clamp(std::fabs(q[3]), 0.0f, 1.0f));
        float t = std::clamp(weight, 0.0f, 1.0f);
        if (ang > 1e-4f) t *= std::min(1.0f, kMaxTurn / ang);
        const float id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        qmath::slerp(id, q, t, outQ[f]);
        if (!std::isfinite(outQ[f][0] + outQ[f][1] + outQ[f][2] + outQ[f][3])) std::memcpy(outQ[f], id, 16);
    }
}

}  // namespace ostim::skel::selftouch
