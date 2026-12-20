// src/body_surface.h — Per-NPC GTA VI body surface measurement from live GM_*/MH_*/BM_* garment/muscle bones
// and runtime radial surface adaptation: shifts hand targets by R_GTA(s, theta) - R_src(s, theta) where R_src
// is the skeleton-inferred Skyrim body surface baked into contact_tracks.bin v2 (zero external body meshes).
//
// Built once per bound skeleton on the script thread (buildRig); pose-thread evaluation (sampleSkyrimContact +
// computeGtaShift) is lock-free, allocation-free, trig-free, and uses < 120 bytes of stack.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "contact_tracks.h"
#include "oanim.h"

namespace ostim::skel::bodysurf {

inline std::atomic<bool> g_enabled{true};

static constexpr int   kSegCount        = contacts::kHandSegs;        // 16 (matches kPartnerSegs)
static constexpr int   kFamCount        = contacts::kSurfaceFamCount; // 10
static constexpr float kMaxInwardShift  = -0.055f;  // meters (slim GTA NPC vs thicker source pack)
static constexpr float kMaxOutwardShift = +0.085f;  // meters (curvy/heavy/morphed GTA NPC vs slimmer source pack)

// Maps kPartnerSegs index (0..15) -> surface family (0..9), -1 for non-surface hand segments (10, 11)
static constexpr int8_t kSegToFam[kSegCount] = {
    0, 1, 2, 3, 4, 5, 6, 6, 7, 7, -1, -1, 8, 8, 9, 9,
};

// Rotation OAnimSlot driving each kPartnerSegs[0..15]
static constexpr uint8_t kSegRotSlot[kSegCount] = {
    static_cast<uint8_t>(SLOT_HEAD),
    static_cast<uint8_t>(SLOT_NECK),
    static_cast<uint8_t>(SLOT_SPINE2),
    static_cast<uint8_t>(SLOT_SPINE1),
    static_cast<uint8_t>(SLOT_SPINE0),
    static_cast<uint8_t>(SLOT_PELVIS),
    static_cast<uint8_t>(SLOT_L_UPPERARM),
    static_cast<uint8_t>(SLOT_R_UPPERARM),
    static_cast<uint8_t>(SLOT_L_FOREARM),
    static_cast<uint8_t>(SLOT_R_FOREARM),
    static_cast<uint8_t>(SLOT_L_HAND),
    static_cast<uint8_t>(SLOT_R_HAND),
    static_cast<uint8_t>(SLOT_L_THIGH),
    static_cast<uint8_t>(SLOT_R_THIGH),
    static_cast<uint8_t>(SLOT_L_CALF),
    static_cast<uint8_t>(SLOT_R_CALF),
};

// Anatomical bounds per family (generous upper bound for thick/morphed GTA bodies)
static constexpr float kFamClamp[kFamCount][2] = {
    {0.055f, 0.150f}, // 0: Head
    {0.032f, 0.115f}, // 1: Neck
    {0.045f, 0.280f}, // 2: UpperChest
    {0.045f, 0.280f}, // 3: UpperTorso
    {0.045f, 0.280f}, // 4: LowerTorso
    {0.055f, 0.290f}, // 5: Pelvis
    {0.025f, 0.120f}, // 6: UArm
    {0.020f, 0.095f}, // 7: FArm
    {0.035f, 0.195f}, // 8: Thigh
    {0.025f, 0.125f}, // 9: Calf
};

// Modeled axial [s_lo, s_hi] per segment (exact match to bake_contacts.py SURFACE_SEG_SPECS)
static constexpr float kSegSRange[kSegCount][2] = {
    {-0.20f, 1.15f}, // 0: Head
    {-0.10f, 1.10f}, // 1: Neck
    { 0.05f, 0.95f}, // 2: UpperChest
    { 0.00f, 1.00f}, // 3: UpperTorso
    { 0.00f, 1.00f}, // 4: LowerTorso
    {-0.60f, 1.25f}, // 5: Pelvis
    { 0.15f, 0.88f}, // 6: L_UArm
    { 0.15f, 0.88f}, // 7: R_UArm
    { 0.15f, 0.80f}, // 8: L_FArm
    { 0.15f, 0.80f}, // 9: R_FArm
    { 0.00f, 1.00f}, // 10: L_Hand
    { 0.00f, 1.00f}, // 11: R_Hand
    { 0.15f, 0.85f}, // 12: L_Thigh
    { 0.15f, 0.85f}, // 13: R_Thigh
    { 0.15f, 0.85f}, // 14: L_Calf
    { 0.15f, 0.85f}, // 15: R_Calf
};

// Canonical Skyrim rest bone vectors jB - jA for limb/central segments (exact match to kSkyRestOff in skeleton_engine.h)
static constexpr float kSkySegVec[kSegCount][3] = {
    { 0.000000f,  0.000000f, +0.140000f}, // 0: Head
    {-0.000199f, +0.026671f, +0.102187f}, // 1: Neck
    {-0.000359f, +0.030540f, +0.313366f}, // 2: UpperChest
    {-0.000146f, -0.012198f, +0.140387f}, // 3: UpperTorso
    {-0.000099f, -0.026777f, +0.122080f}, // 4: LowerTorso
    { 0.000000f,  0.000000f, +0.140000f}, // 5: Pelvis (canonical 14 cm hip-to-waist vertical span)
    {-0.066933f, -0.038404f, -0.316941f}, // 6: L_UArm
    {+0.066933f, -0.038404f, -0.316941f}, // 7: R_UArm
    {-0.051836f, +0.104524f, -0.197326f}, // 8: L_FArm
    {+0.051836f, +0.104524f, -0.197326f}, // 9: R_FArm
    {-0.013988f, +0.017136f, -0.112784f}, // 10: L_Hand
    {+0.013988f, +0.017136f, -0.112784f}, // 11: R_Hand
    {-0.024726f, +0.045234f, -0.505884f}, // 12: L_Thigh
    {+0.024726f, +0.045234f, -0.505884f}, // 13: R_Thigh
    {-0.039613f, -0.076753f, -0.389828f}, // 14: L_Calf
    {+0.039613f, -0.076753f, -0.389828f}, // 15: R_Calf
};

static constexpr int8_t kSegSideSign[kSegCount] = {
    +1, +1, +1, +1, +1, +1, -1, +1, -1, +1, -1, +1, -1, +1, -1, +1,
};

// Canonical Skyrim palm geometry at rest (derived from selftouch::kSkyBase[1..4], exact match to bake_contacts.py)
// Left hand: palm_off = 0.55 * mean(index..pinky), width = |index - pinky|, backDir = outward back-of-hand normal
static constexpr float kSkyHandPalmOff[2][3] = {
    {-0.007686f, +0.009432f, -0.062040f},
    {+0.007686f, +0.009432f, -0.062040f},
};
static constexpr float kSkyHandBackDir[2][3] = {
    {-0.961352f, +0.228345f, +0.153821f},
    {+0.961352f, +0.228345f, +0.153821f},
};
static constexpr float kSkyHandWidthM    = 0.083106f;
static constexpr float kFemaleHandScale  = 0.852f;

// Canonical Skyrim palm center in scene space (matches bake_contacts.py HAND_REST 1:1; female scale 0.852)
inline void skyPalmCenter(int handSide,
                          bool handIsMale,
                          float handActorScale,
                          const float skyWrist[3],
                          const float qHandScene[4],
                          float outPalm[3]) {
    const float scHnd = ((handActorScale > 0.25f) ? handActorScale : 1.0f) * (handIsMale ? 1.0f : kFemaleHandScale);
    const float pOff[3] = {
        kSkyHandPalmOff[handSide][0] * scHnd,
        kSkyHandPalmOff[handSide][1] * scHnd,
        kSkyHandPalmOff[handSide][2] * scHnd,
    };
    float rot[3];
    math::qrot(qHandScene, pOff, rot);
    outPalm[0] = skyWrist[0] + rot[0];
    outPalm[1] = skyWrist[1] + rot[1];
    outPalm[2] = skyWrist[2] + rot[2];
}

// Build orthonormal segment frame columns [ex, ey, ez] stored row-major as 3 column vectors:
//   F[0..2] = ex (outward lateral for limbs, +X right for central)
//   F[3..5] = ey (forward +Y orthogonalized to ez)
//   F[6..8] = ez (bone axis jA -> jB for limbs, +Z up for central)
inline bool buildSegFrame(const float vec[3], int sideSign, bool vertical, float& outLen, float outCols[9]) {
    const float L = math::vlen(vec);
    if (!(L > 0.02f) || !std::isfinite(L)) return false;
    outLen = L;
    if (vertical) {
        outCols[0] = 1.0f; outCols[1] = 0.0f; outCols[2] = 0.0f;
        outCols[3] = 0.0f; outCols[4] = 1.0f; outCols[5] = 0.0f;
        outCols[6] = 0.0f; outCols[7] = 0.0f; outCols[8] = 1.0f;
        return true;
    }
    const float invL = 1.0f / L;
    float ez[3] = {vec[0] * invL, vec[1] * invL, vec[2] * invL};
    const float fwd[3] = {0.0f, 1.0f, 0.0f};
    const float df = math::vdot(fwd, ez);
    float ey[3] = {fwd[0] - df * ez[0], fwd[1] - df * ez[1], fwd[2] - df * ez[2]};
    if (!math::vnorm(ey)) {
        const float alt[3] = {1.0f, 0.0f, 0.0f};
        const float da = math::vdot(alt, ez);
        ey[0] = alt[0] - da * ez[0]; ey[1] = alt[1] - da * ez[1]; ey[2] = alt[2] - da * ez[2];
        if (!math::vnorm(ey)) return false;
    }
    const float out[3] = {static_cast<float>(sideSign), 0.0f, 0.0f};
    const float doz = math::vdot(out, ez);
    const float doy = math::vdot(out, ey);
    float ex[3] = {
        out[0] - doz * ez[0] - doy * ey[0],
        out[1] - doz * ez[1] - doy * ey[1],
        out[2] - doz * ez[2] - doy * ey[2],
    };
    if (!math::vnorm(ex)) return false;
    std::memcpy(&outCols[0], ex, 12);
    std::memcpy(&outCols[3], ey, 12);
    std::memcpy(&outCols[6], ez, 12);
    return true;
}

// Trig-free evaluation of R(s, theta) in meters from unit circle coords (ct = cos(th), st = sin(th))
inline float evalSurface(const float c[8], float s, float ct, float st, int fam) {
    if (fam < 0 || fam >= kFamCount) return 0.0f;
    const float sc = std::clamp(s, -0.5f, 1.3f) - 0.5f;
    const float c2 = ct * ct - st * st;
    const float s2 = 2.0f * st * ct;
    const float r  = c[0] + c[1] * sc + c[2] * (sc * sc)
                   + c[3] * ct + c[4] * st + c[5] * c2 + c[6] * s2 + c[7] * (sc * st);
    return std::clamp(r, kFamClamp[fam][0], kFamClamp[fam][1]);
}

// Tiny stack-only N x N (N <= 8) Gaussian elimination with partial pivoting for bind-time GM_* surface fit
inline bool solveLinearN(int n, double A[8][8], double b[8], double x[8]) {
    for (int col = 0; col < n; ++col) {
        int piv = col;
        double best = std::fabs(A[col][col]);
        for (int row = col + 1; row < n; ++row) {
            const double v = std::fabs(A[row][col]);
            if (v > best) { best = v; piv = row; }
        }
        if (!(best > 1e-12)) return false;
        if (piv != col) {
            for (int k = col; k < n; ++k) std::swap(A[col][k], A[piv][k]);
            std::swap(b[col], b[piv]);
        }
        const double inv = 1.0 / A[col][col];
        for (int row = col + 1; row < n; ++row) {
            const double f = A[row][col] * inv;
            if (f == 0.0) continue;
            for (int k = col + 1; k < n; ++k) A[row][k] -= f * A[col][k];
            b[row] -= f * b[col];
        }
    }
    for (int i = n - 1; i >= 0; --i) {
        double sum = b[i];
        for (int k = i + 1; k < n; ++k) sum -= A[i][k] * x[k];
        x[i] = sum / A[i][i];
        if (!std::isfinite(x[i])) return false;
    }
    return true;
}

struct SegFit {
    float c[8]         = {};
    float frameBind[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // [ex, ey, ez] in GTA bind character space
    float qAlignChar[4] = {0, 0, 0, 1};                // GTA bind -> Skyrim standing alignment in char space
    float lenBind      = 0.0f;
    float sMinFit      = -0.5f;  // actual min axial s of measured GM_* bones (prevents quadratic extrapolation)
    float sMaxFit      =  1.3f;  // actual max axial s of measured GM_* bones
    bool  valid        = false;
};

struct Rig {
    SegFit segs[kSegCount];
    int    validCount = 0;
};

// Evaluate fitted GTA segment surface clamping s to the segment's measured bone span (+-0.08 margin)
inline float evalSegSurface(const SegFit& sf, float s, float ct, float st, int fam) {
    const float sClamped = std::clamp(s, sf.sMinFit - 0.08f, sf.sMaxFit + 0.08f);
    return evalSurface(sf.c, sClamped, ct, st, fam);
}

// Build per-NPC GTA body surface rig from live GM_*/MH_*/BM_* bones (script thread, on bind & live morph updates).
//   getPos(name, outChar[3]): position of a bone in bind-equivalent character space (unscaled).
//   spineChar[6][3]: [0]=HipMid, [1]=Spine0, [2]=Spine1, [3]=Spine2, [4]=Neck, [5]=Head in GTA bind char space.
//   qAlignArmsChar[4][4]: char-space bind alignments for L_UArm, R_UArm, L_FArm, R_FArm.
template <typename GetPos>
inline void buildRig(GetPos&& getPos,
                     const float spineChar[6][3],
                     float gtaPelvisHeight,
                     const float qAlignArmsChar[4][4],
                     Rig& outRig) {
    outRig = Rig{};

    auto fitSegment = [&](int segIdx, const float orig[3], const float vec[3], bool vertical, bool symmetric,
                          const char* const* boneNames, int maxBones, int minRequired,
                          const float* qAlignC, double ridgeBase, double quadRidge,
                          float sLoAccept = -0.75f) {
        const int fam = kSegToFam[segIdx];
        if (fam < 0) return;
        SegFit& sf = outRig.segs[segIdx];
        if (!buildSegFrame(vec, kSegSideSign[segIdx], vertical, sf.lenBind, sf.frameBind)) return;
        if (qAlignC) std::memcpy(sf.qAlignChar, qAlignC, 16);

        double sArr[24], ctArr[24], stArr[24], rArr[24];
        int cnt = 0;
        double rSum = 0.0;
        float sMin =  1e9f;
        float sMax = -1e9f;
        for (int bi = 0; bi < maxBones && cnt < 24; ++bi) {
            if (!boneNames[bi]) continue;
            float p[3];
            if (!getPos(boneNames[bi], p)) continue;
            const float dv[3] = {p[0] - orig[0], p[1] - orig[1], p[2] - orig[2]};
            const float ux = math::vdot(dv, &sf.frameBind[0]);
            const float uy = math::vdot(dv, &sf.frameBind[3]);
            const float uz = math::vdot(dv, &sf.frameBind[6]);
            const float rho = std::sqrt(ux * ux + uy * uy);
            if (!(rho > 0.015f && rho < 0.36f) || !std::isfinite(rho)) continue;
            const float sVal = uz / sf.lenBind;
            if (sVal < sLoAccept || sVal > 1.45f) continue;
            sArr[cnt]  = static_cast<double>(sVal);
            ctArr[cnt] = static_cast<double>(ux / rho);
            stArr[cnt] = static_cast<double>(uy / rho);
            rArr[cnt]  = static_cast<double>(rho);
            rSum += rArr[cnt];
            if (sVal < sMin) sMin = sVal;
            if (sVal > sMax) sMax = sVal;
            ++cnt;
        }
        if (cnt < minRequired) return;
        const double rMean = rSum / static_cast<double>(cnt);

        // Active basis indices: symmetric central drops cos(th) [3] and sin(2th) [6]
        static constexpr int kAllIdx[8]  = {0, 1, 2, 3, 4, 5, 6, 7};
        static constexpr int kSymmIdx[6] = {0, 1, 2, 4, 5, 7};
        const int* act = symmetric ? kSymmIdx : kAllIdx;
        const int  na  = symmetric ? 6 : 8;
        const double regScale[8] = {0.01, 0.35, quadRidge, 0.35, 0.35, 0.80, 0.80, 1.20};

        double ATA[8][8] = {};
        double ATb[8]    = {};
        for (int i = 0; i < cnt; ++i) {
            const double sc = std::clamp(sArr[i], -0.5, 1.3) - 0.5;
            const double ct = ctArr[i], st = stArr[i];
            const double phi[8] = {1.0, sc, sc * sc, ct, st, ct * ct - st * st, 2.0 * st * ct, sc * st};
            for (int r = 0; r < na; ++r) {
                const double pr = phi[act[r]];
                ATb[r] += pr * rArr[i];
                for (int c = 0; c < na; ++c) ATA[r][c] += pr * phi[act[c]];
            }
        }
        for (int r = 0; r < na; ++r) {
            const double lam = ridgeBase * regScale[act[r]];
            ATA[r][r] += lam;
            if (act[r] == 0) ATb[r] += lam * rMean;
        }
        double sol[8] = {};
        if (!solveLinearN(na, ATA, ATb, sol)) return;

        float coef[8] = {};
        for (int r = 0; r < na; ++r) coef[act[r]] = static_cast<float>(sol[r]);

        sf.sMinFit = sMin;
        sf.sMaxFit = sMax;

        // Verify fit residual & sanity bounds before enabling
        double sqErr = 0.0;
        for (int i = 0; i < cnt; ++i) {
            const float pred = evalSurface(coef, static_cast<float>(sArr[i]),
                                           static_cast<float>(ctArr[i]), static_cast<float>(stArr[i]), fam);
            const double e = static_cast<double>(pred) - rArr[i];
            sqErr += e * e;
        }
        const double rms = std::sqrt(sqErr / static_cast<double>(cnt));
        if (!std::isfinite(rms) || rms > 0.032) return;
        if (coef[0] < kFamClamp[fam][0] * 0.7f || coef[0] > kFamClamp[fam][1] * 1.3f) return;

        std::memcpy(sf.c, coef, sizeof(coef));
        sf.valid = true;
        ++outRig.validCount;
    };

    // 1. Thighs (12, 13): 13 GM_L01 surface bones per leg across 3 rings + butt
    static const char* const kLThighBones[13] = {
        "gm_l01_l_thighbutt_cb",
        "gm_l01_l_thigh01_cf", "gm_l01_l_thigh01_o", "gm_l01_l_thigh01_cb", "gm_l01_l_thigh01_i",
        "gm_l01_l_thigh02_cf", "gm_l01_l_thigh02_o", "gm_l01_l_thigh02_cb", "gm_l01_l_thigh02_i",
        "gm_l01_l_knee_cf",    "gm_l01_l_knee_o",    "gm_l01_l_knee_cb",    "gm_l01_l_knee_i",
    };
    static const char* const kRThighBones[13] = {
        "gm_l01_r_thighbutt_cb",
        "gm_l01_r_thigh01_cf", "gm_l01_r_thigh01_o", "gm_l01_r_thigh01_cb", "gm_l01_r_thigh01_i",
        "gm_l01_r_thigh02_cf", "gm_l01_r_thigh02_o", "gm_l01_r_thigh02_cb", "gm_l01_r_thigh02_i",
        "gm_l01_r_knee_cf",    "gm_l01_r_knee_o",    "gm_l01_r_knee_cb",    "gm_l01_r_knee_i",
    };
    float pLTh[3], pLCa[3], pLFo[3], pRTh[3], pRCa[3], pRFo[3];
    if (getPos("skel_l_thigh", pLTh) && getPos("skel_l_calf", pLCa)) {
        const float v[3] = {pLCa[0] - pLTh[0], pLCa[1] - pLTh[1], pLCa[2] - pLTh[2]};
        fitSegment(12, pLTh, v, false, false, kLThighBones, 13, 6, nullptr, 0.08, 2.5);
    }
    if (getPos("skel_r_thigh", pRTh) && getPos("skel_r_calf", pRCa)) {
        const float v[3] = {pRCa[0] - pRTh[0], pRCa[1] - pRTh[1], pRCa[2] - pRTh[2]};
        fitSegment(13, pRTh, v, false, false, kRThighBones, 13, 6, nullptr, 0.08, 2.5);
    }

    // 2. Calves (14, 15): 12 GM_L01 + MH_Calf bones (excluding calf02_cf instep)
    static const char* const kLCalfBones[12] = {
        "gm_l01_l_knee_cf",   "gm_l01_l_knee_o",   "gm_l01_l_knee_cb",   "gm_l01_l_knee_i",
        "gm_l01_l_calf01_cf", "gm_l01_l_calf01_o", "gm_l01_l_calf01_cb", "gm_l01_l_calf01_i",
        "mh_l_calf",
        "gm_l01_l_calf02_o",  "gm_l01_l_calf02_cb", "gm_l01_l_calf02_i",
    };
    static const char* const kRCalfBones[12] = {
        "gm_l01_r_knee_cf",   "gm_l01_r_knee_o",   "gm_l01_r_knee_cb",   "gm_l01_r_knee_i",
        "gm_l01_r_calf01_cf", "gm_l01_r_calf01_o", "gm_l01_r_calf01_cb", "gm_l01_r_calf01_i",
        "mh_r_calf",
        "gm_l01_r_calf02_o",  "gm_l01_r_calf02_cb", "gm_l01_r_calf02_i",
    };
    if (getPos("skel_l_calf", pLCa) && getPos("skel_l_foot", pLFo)) {
        const float v[3] = {pLFo[0] - pLCa[0], pLFo[1] - pLCa[1], pLFo[2] - pLCa[2]};
        fitSegment(14, pLCa, v, false, false, kLCalfBones, 12, 6, nullptr, 0.12, 1.0);
    }
    if (getPos("skel_r_calf", pRCa) && getPos("skel_r_foot", pRFo)) {
        const float v[3] = {pRFo[0] - pRCa[0], pRFo[1] - pRCa[1], pRFo[2] - pRCa[2]};
        fitSegment(15, pRCa, v, false, false, kRCalfBones, 12, 6, nullptr, 0.12, 1.0);
    }

    // 3. Upper Arms (6, 7): 10 GM/BM/MH surface bones + qAlignChar for A-pose -> standing alignment
    static const char* const kLUArmBones[10] = {
        "gm_u01_l_delt_f", "gm_u01_l_delt_b", "gm_u01_l_delt_o",
        "bm_l_deltoiddefinition", "bm_l_tricep",
        "mh_l_innerelbow", "mh_l_outerelbow", "mh_l_elbowupper", "mh_l_triceplower", "mh_l_forearmupper",
    };
    static const char* const kRUArmBones[10] = {
        "gm_u01_r_delt_f", "gm_u01_r_delt_b", "gm_u01_r_delt_o",
        "bm_r_deltoiddefinition", "bm_r_tricep",
        "mh_r_innerelbow", "mh_r_outerelbow", "mh_r_elbowupper", "mh_r_triceplower", "mh_r_forearmupper",
    };
    float pLUa[3], pLFa[3], pRUa[3], pRFa[3];
    if (getPos("skel_l_upperarm", pLUa) && getPos("skel_l_forearm", pLFa)) {
        const float v[3] = {pLFa[0] - pLUa[0], pLFa[1] - pLUa[1], pLFa[2] - pLUa[2]};
        fitSegment(6, pLUa, v, false, false, kLUArmBones, 10, 5, qAlignArmsChar[0], 0.20, 3.0);
    }
    if (getPos("skel_r_upperarm", pRUa) && getPos("skel_r_forearm", pRFa)) {
        const float v[3] = {pRFa[0] - pRUa[0], pRFa[1] - pRUa[1], pRFa[2] - pRUa[2]};
        fitSegment(7, pRUa, v, false, false, kRUArmBones, 10, 5, qAlignArmsChar[1], 0.20, 3.0);
    }

    // 4. Central torso, pelvis & neck (5, 4, 3, 2, 1) using outer convex skin envelope of GTA GM_* rings:
    //    Omits narrow concave midline valleys (gluteal cleft pelvis_cb, spinal crease spine*_cb, and breast
    //    cleavage spine4_cf when female breast bones exist), and includes lower-hip flare (thigh01_o) +
    //    female breast apex bones (gm_bra_*_breast02/03_{c,o}) for accurate curvy/custom body envelopes.
    static const char* const kPelvisBones[18] = {
        "gm_l01_c_pelvis_cf", "gm_l01_c_pelvis_lf", "gm_l01_c_pelvis_l", "gm_l01_c_pelvis_lb",
        "gm_l01_c_pelvis_rb", "gm_l01_c_pelvis_r",  "gm_l01_c_pelvis_rf",
        "gm_u01_c_pelvis_l",  "gm_u01_c_pelvis_r",
        "gm_l01_l_thigh01_o", "gm_l01_r_thigh01_o",
        "gm_l01_c_spine0_cf", "gm_l01_c_spine0_lf", "gm_l01_c_spine0_l", "gm_l01_c_spine0_lb",
        "gm_l01_c_spine0_rb", "gm_l01_c_spine0_r",  "gm_l01_c_spine0_rf",
    };
    static const char* const kLowerTorsoBones[14] = {
        "gm_l01_c_spine0_cf", "gm_l01_c_spine0_lf", "gm_l01_c_spine0_l", "gm_l01_c_spine0_lb",
        "gm_l01_c_spine0_rb", "gm_l01_c_spine0_r",  "gm_l01_c_spine0_rf",
        "gm_l01_c_spine1_cf", "gm_l01_c_spine1_lf", "gm_l01_c_spine1_l", "gm_l01_c_spine1_lb",
        "gm_l01_c_spine1_rb", "gm_l01_c_spine1_r",  "gm_l01_c_spine1_rf",
    };
    static const char* const kUpperTorsoBones[18] = {
        "gm_l01_c_spine1_cf", "gm_l01_c_spine1_lf", "gm_l01_c_spine1_l", "gm_l01_c_spine1_lb",
        "gm_l01_c_spine1_rb", "gm_l01_c_spine1_r",  "gm_l01_c_spine1_rf",
        "gm_u01_c_spine3_cf", "gm_u01_c_spine3_lf", "gm_u01_c_spine3_l", "gm_u01_c_spine3_lb",
        "gm_u01_c_spine3_rb", "gm_u01_c_spine3_r",  "gm_u01_c_spine3_rf",
        "gm_bra_l_breast02_c", "gm_bra_r_breast02_c", "gm_bra_l_breast02_o", "gm_bra_r_breast02_o",
    };
    static const char* const kUpperChestFemale[15] = {
        "gm_u01_c_spine4_lf", "gm_u01_c_spine4_lb", "gm_u01_c_spine4_rb", "gm_u01_c_spine4_rf",
        "gm_u01_c_spine5_cf", "gm_u01_c_spine5_lf", "gm_u01_c_spine5_lb",
        "gm_u01_c_spine5_rb", "gm_u01_c_spine5_rf",
        "gm_u01_l_armpit",    "gm_u01_r_armpit",
        "gm_bra_l_breast03_c", "gm_bra_r_breast03_c", "gm_bra_l_breast03_o", "gm_bra_r_breast03_o",
    };
    static const char* const kUpperChestMale[12] = {
        "gm_u01_c_spine4_cf", "gm_u01_c_spine4_lf", "gm_u01_c_spine4_lb",
        "gm_u01_c_spine4_rb", "gm_u01_c_spine4_rf",
        "gm_u01_c_spine5_cf", "gm_u01_c_spine5_lf", "gm_u01_c_spine5_lb",
        "gm_u01_c_spine5_rb", "gm_u01_c_spine5_rf",
        "gm_u01_l_armpit",    "gm_u01_r_armpit",
    };
    static const char* const kNeckBones[6] = {
        "gm_u01_c_neck1_cf", "gm_u01_c_neck1_lf", "gm_u01_c_neck1_lb",
        "gm_u01_c_neck1_cb", "gm_u01_c_neck1_rb", "gm_u01_c_neck1_rf",
    };

    const float pelvSpan = 0.140f * std::clamp(gtaPelvisHeight / 0.981864f, 0.75f, 1.25f);
    const float vPelv[3] = {0.0f, 0.0f, pelvSpan};
    fitSegment(5, spineChar[0], vPelv, true, true, kPelvisBones, 18, 6, nullptr, 0.15, 2.5, -1.00f);

    auto fitSpineSeg = [&](int segIdx, int aIdx, int bIdx, const char* const* bNames, int nB, int minB, double qR) {
        const float dz = spineChar[bIdx][2] - spineChar[aIdx][2];
        if (!(dz > 0.04f)) return;
        const float v[3] = {0.0f, 0.0f, dz};
        fitSegment(segIdx, spineChar[aIdx], v, true, true, bNames, nB, minB, nullptr, 0.15, qR);
    };
    fitSpineSeg(4, 1, 2, kLowerTorsoBones, 14, 6, 3.0);
    fitSpineSeg(3, 2, 3, kUpperTorsoBones, 18, 6, 3.0);
    {
        float pBr[3];
        const bool hasBreastBones = getPos("gm_bra_l_breast03_c", pBr);
        if (hasBreastBones) fitSpineSeg(2, 3, 4, kUpperChestFemale, 15, 6, 2.5);
        else                fitSpineSeg(2, 3, 4, kUpperChestMale,   12, 6, 2.5);
    }
    {
        float pNk[3];
        const bool hasNk1 = getPos("skel_neck1", pNk);
        const float* origNk = hasNk1 ? pNk : spineChar[4];
        const float dzNk = std::max(0.08f, spineChar[5][2] - origNk[2]);
        const float vNk[3] = {0.0f, 0.0f, dzNk};
        fitSegment(1, origNk, vNk, true, true, kNeckBones, 6, 4, nullptr, 0.25, 12.0);
    }
}

// Compact 32-byte Skyrim contact sample saved in BakedCand before posBuf is overwritten with GTA FK
struct SkySample {
    float s           = 0.0f;
    float ct          = 1.0f;   // cos(theta) in target bone canonical frame
    float st          = 0.0f;   // sin(theta) in target bone canonical frame
    float rSrcNorm    = 0.0f;   // R_src(s, theta) in receiver-normalized meters
    float rhoSkinNorm = 0.0f;   // Skyrim palm inner-skin radius in receiver-normalized meters
    float wAdapt      = 0.0f;   // 0..1 surface adaptation confidence & proximity weight
    bool  motionLock  = false;  // true if CF_MOTION_LOCK (steady attachment: closes small source gap onto R_GTA)
    bool  ok          = false;
};

// Step 2 (while posBuf holds Skyrim positions): compute (s, cos(th), sin(th)), R_src, rhoSkin, and proximity weight
inline SkySample sampleSkyrimContact(int segIdx,
                                     int handSide,
                                     bool handIsMale,
                                     float handActorScale,
                                     const float skyWrist[3],
                                     const float qHandScene[4],
                                     const float skySegOrigin[3],
                                     const float qSegScene[4],
                                     float tgtActorScale,
                                     const contacts::SurfaceProfile* srcSurf,
                                     bool isMotionLock = false) {
    SkySample out{};
    if (!srcSurf || segIdx < 0 || segIdx >= kSegCount) return out;
    const int fam = kSegToFam[segIdx];
    if (fam < 0 || fam >= kFamCount) return out;
    const contacts::SurfaceSeg& sSeg = srcSurf->segs[fam];
    if (sSeg.valid < 32) return out;

    const float scTgt = (tgtActorScale > 0.25f) ? tgtActorScale : 1.0f;
    const float scHnd = ((handActorScale > 0.25f) ? handActorScale : 1.0f) * (handIsMale ? 1.0f : kFemaleHandScale);

    // Reconstruct canonical Skyrim palm center (matches bake_contacts.py HAND_REST)
    float cPalm[3];
    skyPalmCenter(handSide, handIsMale, handActorScale, skyWrist, qHandScene, cPalm);

    // Canonical Skyrim segment rest frame
    float skyLen = 0.0f, skyF[9];
    const bool vert = (segIdx <= 5);
    if (!buildSegFrame(kSkySegVec[segIdx], kSegSideSign[segIdx], vert, skyLen, skyF)) return out;

    // Transform cPalm - skySegOrigin into target segment local frame (normalized by tgtActorScale)
    float qSegInv[4], diffScene[3], diffRest[3];
    math::qconj(qSegScene, qSegInv);
    for (int d = 0; d < 3; ++d) diffScene[d] = cPalm[d] - skySegOrigin[d];
    math::qrot(qSegInv, diffScene, diffRest);

    const float invSc = 1.0f / scTgt;
    const float ux  = math::vdot(diffRest, &skyF[0]) * invSc;
    const float uy  = math::vdot(diffRest, &skyF[3]) * invSc;
    const float uz  = math::vdot(diffRest, &skyF[6]) * invSc;
    const float rho = std::sqrt(ux * ux + uy * uy);
    if (!(rho > 0.015f) || !std::isfinite(rho)) return out;

    const float ct = ux / rho;
    const float st = uy / rho;
    const float s  = uz / skyLen;

    // Axial fade inside modeled segment range so joint-hinge transitions are C1-smooth
    const float sLo = kSegSRange[segIdx][0];
    const float sHi = kSegSRange[segIdx][1];
    const float wAxial = math::smoothstep(sLo - 0.10f, sLo, s) * (1.0f - math::smoothstep(sHi, sHi + 0.10f, s));
    if (wAxial < 1e-4f) return out;

    // Palm skin radius (accounting for 30% metacarpal half-thickness when palm faces bone)
    float hBackScene[3], hBackRest[3];
    math::qrot(qHandScene, kSkyHandBackDir[handSide], hBackScene);
    math::qrot(qSegInv, hBackScene, hBackRest);
    const float hx = math::vdot(hBackRest, &skyF[0]);
    const float hy = math::vdot(hBackRest, &skyF[3]);
    const float facing = std::clamp(hx * ct + hy * st, 0.0f, 1.0f);
    const float skinOff = 0.30f * kSkyHandWidthM * scHnd * invSc * facing;
    const float rhoSkin = std::max(0.015f, rho - skinOff);

    const float rSrc = evalSurface(sSeg.c, s, ct, st, fam);
    const float resid = rhoSkin - rSrc;

    // Proximity window: full weight inside [-30 mm, +18 mm], smooth falloff outside (rejects floating non-contacts)
    const float wOut  = 1.0f - math::smoothstep(0.018f, 0.042f, resid);
    const float wIn   = math::smoothstep(-0.055f, -0.030f, resid);
    const float wConf = static_cast<float>(sSeg.valid) / 255.0f;
    const float w     = wConf * wAxial * wOut * wIn;
    if (w < 1e-4f) return out;

    out.s           = s;
    out.ct          = ct;
    out.st          = st;
    out.rSrcNorm    = rSrc;
    out.rhoSkinNorm = rhoSkin;
    out.wAdapt      = w;
    out.motionLock  = isMotionLock;
    out.ok          = true;
    return out;
}

// Step 5 (after evalGtaContactFK): compute scene-space radial shift adapting the palm to the live GTA body surface.
//   - For motion-locked contacts (CF_MOTION_LOCK) with a small steady source discrepancy (|resid| <= ~22 mm),
//     smoothly seats the palm inner skin flush onto R_GTA(s, theta) — closing tiny Blender hover gaps AND lifting
//     slight source compression while tracking any custom GTA body thickness.
//   - For non-locked (sliding) skin-band contacts, adapts radially by R_GTA - R_src and prevents sinking below R_GTA.
inline bool computeGtaShift(const SkySample& sk,
                            int segIdx,
                            const Rig& gtaRig,
                            const float qTgtSegScene[4],
                            float tgtEntityScale,
                            float tgtSkyBodyScale,
                            float attenWeight,
                            float outShift[3]) {
    outShift[0] = outShift[1] = outShift[2] = 0.0f;
    if (!sk.ok || attenWeight <= 1e-4f || segIdx < 0 || segIdx >= kSegCount) return false;
    const int fam = kSegToFam[segIdx];
    if (fam < 0 || fam >= kFamCount) return false;
    const SegFit& gSeg = gtaRig.segs[segIdx];
    if (!gSeg.valid) return false;

    const float entSc        = (tgtEntityScale > 0.25f) ? tgtEntityScale : 1.0f;
    const float rGtaWorld    = evalSegSurface(gSeg, sk.s, sk.ct, sk.st, fam) * entSc;
    const float rSrcWorld    = sk.rSrcNorm * tgtSkyBodyScale;
    const float rhoSkinWorld = sk.rhoSkinNorm * tgtSkyBodyScale;
    const float residWorld   = rhoSkinWorld - rSrcWorld;

    // Motion-locked steady attachment: seat flush on R_GTA (closes small source gap/compression smoothly)
    const float seatW = sk.motionLock ? (1.0f - math::smoothstep(0.016f, 0.028f, std::fabs(residWorld))) : 0.0f;
    // Preserve intentional positive hover when not motion-locked, but never sink palm below R_GTA
    const float keepGap = (1.0f - seatW) * std::max(0.0f, residWorld);
    const float targetRhoSkin = rGtaWorld + keepGap;

    const float deltaR = std::clamp(targetRhoSkin - rhoSkinWorld, kMaxInwardShift, kMaxOutwardShift);
    const float mag    = sk.wAdapt * attenWeight * deltaR;
    if (std::fabs(mag) < 1e-5f || !std::isfinite(mag)) return false;

    // Outward radial unit vector at (ct, st) in GTA bind char space, rotated to live scene space
    const float radBind[3] = {
        sk.ct * gSeg.frameBind[0] + sk.st * gSeg.frameBind[3],
        sk.ct * gSeg.frameBind[1] + sk.st * gSeg.frameBind[4],
        sk.ct * gSeg.frameBind[2] + sk.st * gSeg.frameBind[5],
    };
    float qLive[4], radScene[3];
    math::qmul(qTgtSegScene, gSeg.qAlignChar, qLive);
    math::qrot(qLive, radBind, radScene);
    if (!math::vnorm(radScene)) return false;

    outShift[0] = radScene[0] * mag;
    outShift[1] = radScene[1] * mag;
    outShift[2] = radScene[2] * mag;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
//  Live Directional Body Surface Signed-Distance Query & Universal Per-Phalanx Finger Un-curling
//  (Pose-thread safe: lock-free, allocation-free, trig-free, O(1) stack)
// ---------------------------------------------------------------------------------------------------------------------

// Evaluates signed distance (m; negative = inside skin) from scene-space point `pt` to one GTA body segment's
// live fitted surface R_GTA(s, theta). Outputs unit outward radial normal `outN`.
inline float evalSegSDF(const float pt[3],
                        int segIdx,
                        const float segOriginScene[3],
                        const float qSegScene[4],
                        const Rig& gtaRig,
                        float entScale,
                        float outN[3]) {
    outN[0] = 0.0f; outN[1] = 0.0f; outN[2] = 1.0f;
    if (segIdx < 0 || segIdx >= kSegCount) return 1.0f;
    const int fam = kSegToFam[segIdx];
    const SegFit& sf = gtaRig.segs[segIdx];
    if (fam < 0 || !sf.valid || sf.lenBind < 0.02f) return 1.0f;

    const float S = (entScale > 0.25f) ? entScale : 1.0f;
    float qLive[4], qInv[4], diff[3], dv[3];
    math::qmul(qSegScene, sf.qAlignChar, qLive);
    math::qconj(qLive, qInv);
    diff[0] = pt[0] - segOriginScene[0];
    diff[1] = pt[1] - segOriginScene[1];
    diff[2] = pt[2] - segOriginScene[2];
    math::qrot(qInv, diff, dv);

    const float ux = math::vdot(dv, &sf.frameBind[0]);
    const float uy = math::vdot(dv, &sf.frameBind[3]);
    const float uz = math::vdot(dv, &sf.frameBind[6]);
    const float s  = uz / (sf.lenBind * S);

    // Smooth axial cap outside measured GM_* bone span
    const float sLo = sf.sMinFit - 0.14f;
    const float sHi = sf.sMaxFit + 0.14f;
    if (s < sLo || s > sHi) return 1.0f;

    const float rho = std::sqrt(ux * ux + uy * uy);
    if (rho < 1e-4f) {
        const float rDef = std::clamp(sf.c[0], kFamClamp[fam][0], kFamClamp[fam][1]) * S;
        math::qrot(qLive, &sf.frameBind[0], outN);
        math::vnorm(outN);
        return -rDef;
    }

    const float ct = ux / rho;
    const float st = uy / rho;
    const float rSurf = evalSegSurface(sf, s, ct, st, fam) * S;

    // Taper axial ends smoothly over 0.14 segment-lengths beyond [sMinFit, sMaxFit]
    float endMargin = 0.0f;
    if (s < sf.sMinFit)      endMargin = ((sf.sMinFit - s) / 0.14f) * 0.045f * S;
    else if (s > sf.sMaxFit) endMargin = ((s - sf.sMaxFit) / 0.14f) * 0.045f * S;

    const float radBind[3] = {
        ct * sf.frameBind[0] + st * sf.frameBind[3],
        ct * sf.frameBind[1] + st * sf.frameBind[4],
        ct * sf.frameBind[2] + st * sf.frameBind[5],
    };
    math::qrot(qLive, radBind, outN);
    if (!math::vnorm(outN)) { outN[0] = 0.0f; outN[1] = 0.0f; outN[2] = 1.0f; }

    return (rho - rSurf) + endMargin;
}

// Universal 2-stage anatomical finger un-curler against live GTA body surfaces:
//   Stage 1: Binary-searches minimum natural un-curl t in [0..1] straightening animated finger curls toward flat
//            open hand (qHandScene) until all 3 distal points (PIP, DIP, Tip) clear every body surface.
//   Stage 2: If a straight finger still clips a convex body surface (e.g. curved buttock/thigh/breast),
//            gently drapes MCP (<=40 deg), PIP (<=20 deg), DIP (<=15 deg) outward along the surface normal.
// Outputs per-joint scene-space delta quaternions outDeltaQ[5][3][4] (qFinal * inv(qAnim)), Identity when clear.
template <typename QuerySDF>
inline void uncurlFingers(const float wristScene[3],
                          const float qHandScene[4],
                          const float fingerBase[5][3],
                          const float fingerSeg[5][2][3],
                          const float qAnimScene[5][3][4],
                          float entScale,
                          QuerySDF&& querySDF,
                          float outDeltaQ[5][3][4]) {
    static constexpr float kId[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
    static constexpr float kTipFrac   = 0.9f;
    static constexpr float kDegToRad  = 3.14159265358979323846f / 180.0f;
    static constexpr float kMaxExt[3] = {40.0f * kDegToRad, 20.0f * kDegToRad, 15.0f * kDegToRad};

    const float S = (entScale > 0.25f) ? entScale : 1.0f;
    const float rFinger = 0.008f * S;  // 8 mm anatomical finger half-thickness

    float qHandInv[4];
    math::qconj(qHandScene, qHandInv);

    for (int f = 0; f < 5; ++f) {
        for (int j = 0; j < 3; ++j) std::memcpy(outDeltaQ[f][j], kId, 16);

        // Parent-relative authored finger joint curls
        float qLoc[3][4], qInv0[4], qInv1[4];
        math::qmul(qHandInv, qAnimScene[f][0], qLoc[0]); qmath::normalize(qLoc[0]);
        math::qconj(qAnimScene[f][0], qInv0);
        math::qmul(qInv0, qAnimScene[f][1], qLoc[1]);    qmath::normalize(qLoc[1]);
        math::qconj(qAnimScene[f][1], qInv1);
        math::qmul(qInv1, qAnimScene[f][2], qLoc[2]);    qmath::normalize(qLoc[2]);

        float p0[3], bRot[3];
        math::qrot(qHandScene, fingerBase[f], bRot);
        for (int d = 0; d < 3; ++d) p0[d] = wristScene[d] + bRot[d] * S;

        const float seg2[3] = {
            fingerSeg[f][1][0] * kTipFrac,
            fingerSeg[f][1][1] * kTipFrac,
            fingerSeg[f][1][2] * kTipFrac,
        };

        auto evalChain = [&](float uncurlT, const float extQ[3][4], float pts[4][3], float qFinal[3][4]) {
            std::memcpy(pts[0], p0, 12);
            float qCur[4];
            std::memcpy(qCur, qHandScene, 16);
            for (int j = 0; j < 3; ++j) {
                float ql[4], qt[4];
                if (uncurlT > 1e-4f) qmath::slerp(qLoc[j], kId, uncurlT, ql);
                else                 std::memcpy(ql, qLoc[j], 16);
                math::qmul(qCur, ql, qt);
                math::qmul(extQ[j], qt, qCur);
                qmath::normalize(qCur);
                std::memcpy(qFinal[j], qCur, 16);
                const float* sv = (j == 0) ? fingerSeg[f][0] : ((j == 1) ? fingerSeg[f][1] : seg2);
                float sr[3];
                math::qrot(qCur, sv, sr);
                for (int d = 0; d < 3; ++d) pts[j + 1][d] = pts[j][d] + sr[d] * S;
            }
        };

        auto maxPen = [&](const float pts[4][3]) -> float {
            float worst = -1e9f;
            float nTmp[3];
            for (int k = 1; k < 4; ++k) {
                const float pen = rFinger - querySDF(pts[k], nTmp);
                if (pen > worst) worst = pen;
            }
            return worst;
        };

        float extQ[3][4] = {{0, 0, 0, 1}, {0, 0, 0, 1}, {0, 0, 0, 1}};
        float pts[4][3], qFinal[3][4];
        evalChain(0.0f, extQ, pts, qFinal);
        const float initPen = maxPen(pts);
        if (initPen <= 0.001f) continue;  // Clean: zero change to authored finger pose!

        // Stage 1: Natural un-curl toward straight open hand (minimum t in [0..1] that clears skin)
        float uncurlT = 1.0f;
        evalChain(1.0f, extQ, pts, qFinal);
        if (maxPen(pts) <= 0.001f) {
            float lo = 0.0f, hi = 1.0f;
            for (int bs = 0; bs < 6; ++bs) {
                const float mid = 0.5f * (lo + hi);
                evalChain(mid, extQ, pts, qFinal);
                if (maxPen(pts) <= 0.001f) hi = mid;
                else                       lo = mid;
            }
            uncurlT = hi;
            evalChain(uncurlT, extQ, pts, qFinal);
        } else {
            // Stage 2: Gentle dorsal drape past straight hand (MCP <= 40, PIP <= 20, DIP <= 15 deg)
            float totAng[3] = {0.0f, 0.0f, 0.0f};
            for (int it = 0; it < 5; ++it) {
                bool moved = false;
                for (int j = 0; j < 3; ++j) {
                    float worstP = 0.0f, worstN[3] = {0.0f, 0.0f, 1.0f};
                    int   worstK = -1;
                    for (int k = j + 1; k < 4; ++k) {
                        float nTmp[3];
                        const float pen = rFinger - querySDF(pts[k], nTmp);
                        if (pen > worstP) {
                            worstP = pen;
                            worstK = k;
                            std::memcpy(worstN, nTmp, 12);
                        }
                    }
                    if (worstP <= 0.001f || worstK < 0) continue;
                    const float lever[3] = {
                        pts[worstK][0] - pts[j][0],
                        pts[worstK][1] - pts[j][1],
                        pts[worstK][2] - pts[j][2],
                    };
                    const float L = math::vlen(lever);
                    if (L < 0.005f) continue;
                    const float nl = math::vdot(worstN, lever) / (L * L);
                    const float nPerp[3] = {
                        worstN[0] - nl * lever[0],
                        worstN[1] - nl * lever[1],
                        worstN[2] - nl * lever[2],
                    };
                    const float npLen = math::vlen(nPerp);
                    if (npLen < 0.10f) continue;
                    float ax[3];
                    math::vcross(lever, nPerp, ax);
                    if (!math::vnorm(ax)) continue;
                    const float dAng = std::asin(std::clamp((worstP * 1.05f) / std::max(L * npLen, 1e-4f), 0.0f, 0.85f));
                    const float step = std::min(dAng, std::max(0.0f, kMaxExt[j] - totAng[j]));
                    if (step > 1e-4f) {
                        float qStep[4], qNew[4];
                        qmath::fromAxisAngle(ax, step, qStep);
                        math::qmul(qStep, extQ[j], qNew);
                        qmath::normalize(qNew);
                        std::memcpy(extQ[j], qNew, 16);
                        totAng[j] += step;
                        evalChain(uncurlT, extQ, pts, qFinal);
                        moved = true;
                    }
                }
                if (!moved) break;
            }
        }

        // Convert qFinal[j] to delta quaternion qFinal[j] * inv(qAnimScene[f][j])
        for (int j = 0; j < 3; ++j) {
            float qAInv[4], qD[4];
            math::qconj(qAnimScene[f][j], qAInv);
            math::qmul(qFinal[j], qAInv, qD);
            qmath::normalize(qD);
            if (std::isfinite(qD[0] + qD[1] + qD[2] + qD[3])) {
                std::memcpy(outDeltaQ[f][j], qD, 16);
            }
        }
    }
}

}  // namespace ostim::skel::bodysurf
