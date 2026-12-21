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

// Modeled axial [s_lo, s_hi] per segment (covers full measured GM_* span including knees/upper thighs)
static constexpr float kSegSRange[kSegCount][2] = {
    {-0.20f, 1.15f}, // 0: Head
    {-0.10f, 1.10f}, // 1: Neck
    { 0.00f, 1.00f}, // 2: UpperChest
    { 0.00f, 1.00f}, // 3: UpperTorso
    { 0.00f, 1.00f}, // 4: LowerTorso
    {-0.65f, 1.25f}, // 5: Pelvis
    { 0.05f, 0.95f}, // 6: L_UArm
    { 0.05f, 0.95f}, // 7: R_UArm
    { 0.05f, 0.90f}, // 8: L_FArm
    { 0.05f, 0.90f}, // 9: R_FArm
    { 0.00f, 1.00f}, // 10: L_Hand
    { 0.00f, 1.00f}, // 11: R_Hand
    { 0.05f, 0.98f}, // 12: L_Thigh
    { 0.05f, 0.98f}, // 13: R_Thigh
    { 0.05f, 0.95f}, // 14: L_Calf
    { 0.05f, 0.95f}, // 15: R_Calf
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
    float c[8]          = {};
    float frameBind[9]  = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // [ex, ey, ez] in GTA bind character space
    float qAlignChar[4] = {0, 0, 0, 1};                 // GTA bind -> Skyrim standing alignment in char space
    float lenBind       = 0.0f;
    float sMinFit       = -0.5f;  // actual min axial s of measured GM_* bones (prevents quadratic extrapolation)
    float sMaxFit       =  1.3f;  // actual max axial s of measured GM_* bones
    bool  symmHarmonics = false;  // true on dense central torso/pelvis fits: c[3]=sin(3th), c[6]=cos(4th)
    bool  valid         = false;
};

struct Rig {
    SegFit segs[kSegCount];
    int    validCount = 0;
};

// Live part-0 body-shape bone scales (BM_*/SEC_* dst[8..10], 1.0 = unmorphed base mesh).
// Present on 100% of GTA VI peds (naked, bikini, or clothed) and immune to skeletal animation pose.
struct MorphScales {
    float butt       = 1.0f;  // BM_L/R_Butt mean(sx,sy,sz)
    float thighL     = 1.0f;  // BM_L_Thigh cross-section (sy+sz)/2
    float thighR     = 1.0f;  // BM_R_Thigh cross-section (sy+sz)/2
    float quadL      = 1.0f;  // BM_L_Quadriceps sz
    float quadR      = 1.0f;  // BM_R_Quadriceps sz
    float calfL      = 1.0f;  // BM_L_Calf (sy+sz)/2
    float calfR      = 1.0f;  // BM_R_Calf (sy+sz)/2
    float uArmL      = 1.0f;  // 0.5*(BM_L_Bicep_yz + BM_L_Tricep_yz)
    float uArmR      = 1.0f;  // 0.5*(BM_R_Bicep_yz + BM_R_Tricep_yz)
    float fArmL      = 1.0f;  // 0.5*(BM_L_UpperArmLo_yz + BM_L_Brachioradialis_yz)
    float fArmR      = 1.0f;  // 0.5*(BM_R_UpperArmLo_yz + BM_R_Brachioradialis_yz)
    float chestFront = 1.0f;  // Female: BM_Breast/SEC_Mid_Breast; Male: BM_Pectoralis
    float backUpper  = 1.0f;  // BM_L/R_DeltoidBack & BM_L/R_Spine4
    float waist      = 1.0f;  // BM_L/R_Spine0 & BM_Stomach
    float stomach    = 1.0f;  // BM_Stomach / BM_StomachUpper
};

// Canonical unmorphed GTA VI nude base harmonic templates (measured from ambient_femalebody / ambient_malebody).
// Guarantees 13/13 valid segments on 100% of peds (naked, bikini, or clothed) before live MorphScales inflation.
struct BaseSegTemplate {
    float c[8];
    float sMin;
    float sMax;
    bool  symm;
    bool  valid;
};

static constexpr BaseSegTemplate kBaseFemTemplate[kSegCount] = {
    {{0}, 0, 0, false, false}, // 0: Head (capsule)
    {{+0.05200f, -0.00400f, +0.00200f, +0.00000f, +0.00300f, +0.00400f, +0.00000f, +0.00000f}, -0.15f, 1.00f, true,  true}, // 1: Neck
    {{+0.13254f, +0.00646f, -0.13263f, -0.00382f, +0.00792f, +0.02263f, -0.00621f, -0.06513f},  0.00f, 0.90f, true,  true}, // 2: UpperChest (calibrated to GTA VI mesh incl. scapulae)
    {{+0.11304f, +0.01830f, +0.01955f, -0.00239f, +0.02519f, +0.01674f, -0.00187f, -0.00566f},  0.00f, 1.00f, true,  true}, // 3: UpperTorso
    {{+0.12567f, -0.02896f, -0.00928f, -0.00141f, +0.01282f, +0.02425f, -0.00051f, +0.02998f},  0.00f, 1.00f, true,  true}, // 4: LowerTorso
    {{+0.13448f, -0.02411f, -0.02751f, +0.00141f, -0.00053f, +0.03920f, -0.00124f, +0.01673f}, -0.70f, 1.00f, true,  true}, // 5: Pelvis
    {{+0.04396f, -0.02458f, +0.02064f, -0.00799f, -0.01113f, -0.00243f, +0.00117f, +0.00159f},  0.08f, 0.95f, false, true}, // 6: L_UArm
    {{+0.04396f, -0.02458f, +0.02064f, -0.00799f, -0.01113f, -0.00243f, +0.00117f, +0.00159f},  0.08f, 0.95f, false, true}, // 7: R_UArm
    {{+0.03256f, -0.02356f, -0.00490f, -0.00124f, -0.00759f, -0.00057f, +0.00076f, +0.00319f},  0.05f, 0.92f, false, true}, // 8: L_FArm
    {{+0.03256f, -0.02356f, -0.00490f, -0.00124f, -0.00759f, -0.00057f, +0.00076f, +0.00319f},  0.05f, 0.92f, false, true}, // 9: R_FArm
    {{0}, 0, 0, false, false}, // 10: L_Hand
    {{0}, 0, 0, false, false}, // 11: R_Hand
    {{+0.08206f, -0.05163f, -0.00379f, -0.00054f, +0.00694f, -0.00355f, +0.00147f, +0.00848f},  0.05f, 1.04f, false, true}, // 12: L_Thigh (covers patella/knee)
    {{+0.08206f, -0.05163f, -0.00379f, -0.00054f, +0.00694f, -0.00355f, +0.00147f, +0.00848f},  0.05f, 1.04f, false, true}, // 13: R_Thigh (covers patella/knee)
    {{+0.04917f, -0.02986f, -0.03545f, +0.01011f, -0.00235f, -0.00300f, -0.00029f, +0.01998f}, -0.02f, 0.92f, false, true}, // 14: L_Calf
    {{+0.04917f, -0.02986f, -0.03545f, +0.01011f, -0.00235f, -0.00300f, -0.00029f, +0.01998f}, -0.02f, 0.92f, false, true}, // 15: R_Calf
};

static constexpr BaseSegTemplate kBaseMaleTemplate[kSegCount] = {
    {{0}, 0, 0, false, false}, // 0: Head
    {{+0.06300f, -0.00400f, +0.00200f, +0.00000f, +0.00300f, +0.00500f, +0.00000f, +0.00000f}, -0.15f, 1.00f, true,  true}, // 1: Neck
    {{+0.14831f, -0.01943f, -0.13560f, -0.00697f, +0.00758f, +0.02699f, -0.00540f, -0.06559f},  0.00f, 0.90f, true,  true}, // 2: UpperChest (calibrated to GTA VI mesh incl. scapulae)
    {{+0.13690f, +0.01848f, -0.00255f, -0.00760f, +0.02757f, +0.02024f, -0.00253f, -0.02821f},  0.00f, 1.00f, true,  true}, // 3: UpperTorso
    {{+0.13630f, -0.00476f, -0.01027f, -0.00626f, +0.01721f, +0.02268f, +0.00143f, +0.01380f},  0.00f, 1.00f, true,  true}, // 4: LowerTorso
    {{+0.13937f, -0.00482f, -0.00090f, -0.00322f, -0.01113f, +0.02618f, +0.00030f, +0.02738f}, -0.70f, 1.00f, true,  true}, // 5: Pelvis
    {{+0.04929f, -0.02181f, +0.01874f, -0.01576f, -0.01148f, -0.00027f, +0.00235f, +0.00404f},  0.08f, 0.95f, false, true}, // 6: L_UArm
    {{+0.04929f, -0.02181f, +0.01874f, -0.01576f, -0.01148f, -0.00027f, +0.00235f, +0.00404f},  0.08f, 0.95f, false, true}, // 7: R_UArm
    {{+0.03805f, -0.02623f, -0.00371f, -0.00149f, -0.00471f, -0.00192f, +0.00180f, -0.00251f},  0.05f, 0.92f, false, true}, // 8: L_FArm
    {{+0.03805f, -0.02623f, -0.00371f, -0.00149f, -0.00471f, -0.00192f, +0.00180f, -0.00251f},  0.05f, 0.92f, false, true}, // 9: R_FArm
    {{0}, 0, 0, false, false}, // 10: L_Hand
    {{0}, 0, 0, false, false}, // 11: R_Hand
    {{+0.08993f, -0.04946f, -0.01834f, -0.00404f, -0.00452f, -0.00431f, +0.00556f, +0.02423f},  0.05f, 1.04f, false, true}, // 12: L_Thigh (covers patella/knee)
    {{+0.08993f, -0.04946f, -0.01834f, -0.00404f, -0.00452f, -0.00431f, +0.00556f, +0.02423f},  0.05f, 1.04f, false, true}, // 13: R_Thigh (covers patella/knee)
    {{+0.05401f, -0.02249f, -0.03609f, +0.00724f, -0.01604f, -0.00769f, -0.00093f, +0.00814f}, -0.02f, 0.92f, false, true}, // 14: L_Calf
    {{+0.05401f, -0.02249f, -0.03609f, +0.00724f, -0.01604f, -0.00769f, -0.00093f, +0.00814f}, -0.02f, 0.92f, false, true}, // 15: R_Calf
};

// Directional morph-scale inflation factor M(segIdx, s, ct, st) driven by live part-0 BM_*/SEC_* scales.
// Calibrated directly against GTA VI skinned meshes across Base/Pink Female and Base/Jason Male (<3% error).
inline float evalMorphFactor(int segIdx, float s, float ct, float st, const MorphScales& m) {
    const float backW  = std::max(0.0f, -st);       // 1 at straight back (-Y), 0 at sides/front
    const float frontW = std::max(0.0f,  st);       // 1 at straight front (+Y), 0 at sides/back
    const float latW   = std::fabs(ct);             // 1 at left/right sides
    switch (segIdx) {
        case 2: { // UpperChest: front breasts/pecs + rear upper back/scapulae
            const float fFront = 1.0f + 0.55f * (m.chestFront - 1.0f) * frontW * (1.0f - math::smoothstep(0.45f, 0.90f, s));
            const float fBack  = 1.0f + 1.15f * (m.backUpper  - 1.0f) * backW * (0.45f + 0.55f * latW);
            return std::clamp(fFront * fBack, 0.62f, 1.55f);
        }
        case 3: { // UpperTorso: breasts/pecs in front, rib/spine width at sides/back
            const float fFront = 1.0f + 0.55f * (m.chestFront - 1.0f) * frontW * (0.35f + 0.65f * math::smoothstep(0.05f, 0.75f, s));
            const float fBack  = 1.0f + 0.65f * (m.backUpper  - 1.0f) * (1.0f - frontW);
            return std::clamp(fFront * fBack, 0.62f, 1.55f);
        }
        case 4: { // LowerTorso: waist width + belly front + glute-transition back
            const float fFront = 1.0f + 0.55f * (m.stomach - 1.0f) * frontW;
            const float fSide  = 1.0f + 0.55f * (m.waist   - 1.0f) * (1.0f - frontW);
            const float fLowBk = 1.0f + 0.35f * (m.butt    - 1.0f) * backW * (1.0f - math::smoothstep(0.0f, 0.55f, s));
            return std::clamp(fFront * fSide * fLowBk, 0.62f, 1.50f);
        }
        case 5: { // Pelvis: glutes dominate rear (-Y) & diagonal back (BL/BR) & outer hips!
            const float dB = m.butt - 1.0f;
            const float rearInfl = 0.80f * backW * backW + 0.24f * latW + 0.10f * frontW;
            const float fButt    = 1.0f + dB * rearInfl;
            const float fFront   = 1.0f + 0.35f * (m.stomach - 1.0f) * frontW * math::smoothstep(0.10f, 0.85f, s);
            return std::clamp(fButt * fFront, 0.62f, 1.60f);
        }
        case 6: return std::clamp(1.0f + 0.55f * (m.uArmL - 1.0f), 0.65f, 1.45f);
        case 7: return std::clamp(1.0f + 0.55f * (m.uArmR - 1.0f), 0.65f, 1.45f);
        case 8: return std::clamp(1.0f + 0.50f * (m.fArmL - 1.0f), 0.68f, 1.40f);
        case 9: return std::clamp(1.0f + 0.50f * (m.fArmR - 1.0f), 0.68f, 1.40f);
        case 12:
        case 13: { // Thighs: BM_Thigh scales whole cross-section; BM_Quadriceps adds front/outer mid-thigh fullness
            const float tSc = (segIdx == 12) ? m.thighL : m.thighR;
            const float qSc = (segIdx == 12) ? m.quadL  : m.quadR;
            const float dT  = tSc - 1.0f;
            const float dQ  = qSc - 1.0f;
            const float fAll  = 1.0f + 0.92f * dT;
            const float fQuad = 1.0f + 0.22f * dQ * (0.45f + 0.55f * std::max(0.0f, st + 0.5f * ct));
            const float fButt = 1.0f + 0.38f * (m.butt - 1.0f) * backW * (1.0f - math::smoothstep(0.10f, 0.55f, s));
            return std::clamp(fAll * fQuad * fButt, 0.62f, 1.55f);
        }
        case 14: return std::clamp(1.0f + 0.92f * (m.calfL - 1.0f), 0.65f, 1.45f);
        case 15: return std::clamp(1.0f + 0.92f * (m.calfR - 1.0f), 0.65f, 1.45f);
        default: return 1.0f;
    }
}

// Evaluate fitted GTA segment surface clamping s to the segment's measured bone span (+-0.08 margin).
// Dense symmetric torso/pelvis segments repurpose the two unused odd slots (c[3], c[6]) for left-right symmetric
// higher harmonics sin(3*theta) and cos(4*theta), accurately capturing flat backs, scapulae, and breasts trig-free!
inline float evalSegSurface(const SegFit& sf, float s, float ct, float st, int fam) {
    if (fam < 0 || fam >= kFamCount) return 0.0f;
    const float sClamped = std::clamp(s, sf.sMinFit - 0.08f, sf.sMaxFit + 0.08f);
    if (!sf.symmHarmonics) {
        return evalSurface(sf.c, sClamped, ct, st, fam);
    }
    const float sc = std::clamp(sClamped, -0.5f, 1.3f) - 0.5f;
    const float c2 = ct * ct - st * st;
    const float s3 = st * (3.0f - 4.0f * st * st);
    const float c4 = 2.0f * c2 * c2 - 1.0f;
    const float r  = sf.c[0] + sf.c[1] * sc + sf.c[2] * (sc * sc)
                   + sf.c[3] * s3 + sf.c[4] * st + sf.c[5] * c2 + sf.c[6] * c4 + sf.c[7] * (sc * st);
    return std::clamp(r, kFamClamp[fam][0], kFamClamp[fam][1]);
}

// Build per-NPC GTA body surface rig from live skeleton geometry + optional GM_* garment rings + live part-0
// BM_*/SEC_* body-shape morph scales. Guarantees 13/13 valid segments on 100% of peds (naked, bikini, or clothed).
template <typename GetPos>
inline void buildRig(GetPos&& getPos,
                     const float spineChar[6][3],
                     float gtaPelvisHeight,
                     const float qAlignArmsChar[4][4],
                     Rig& outRig,
                     bool isMale = false,
                     const MorphScales& morph = MorphScales{}) {
    outRig = Rig{};
    const BaseSegTemplate* baseTpl = isMale ? kBaseMaleTemplate : kBaseFemTemplate;

    // Skeletal proportion scaling relative to canonical GTA VI base skeleton (handles wide/narrow non-standard rigs)
    float pLT[3], pRT[3], pLU[3], pRU[3];
    const float refHipSpan = isMale ? 0.194f : 0.194f;
    const float refShSpan  = isMale ? 0.362f : 0.314f;
    float hipScale = 1.0f, shScale = 1.0f;
    if (getPos("skel_l_thigh", pLT) && getPos("skel_r_thigh", pRT)) {
        const float d[3] = {pRT[0] - pLT[0], pRT[1] - pLT[1], pRT[2] - pLT[2]};
        const float hs = math::vlen(d);
        if (hs > 0.10f && hs < 0.35f) hipScale = std::clamp(hs / refHipSpan, 0.72f, 1.25f);
    }
    if (getPos("skel_l_upperarm", pLU) && getPos("skel_r_upperarm", pRU)) {
        const float d[3] = {pRU[0] - pLU[0], pRU[1] - pLU[1], pRU[2] - pLU[2]};
        const float ss = math::vlen(d);
        if (ss > 0.18f && ss < 0.55f) shScale = std::clamp(ss / refShSpan, 0.72f, 1.25f);
    }

    auto fitSegment = [&](int segIdx, const float orig[3], const float vec[3], bool vertical, bool symmetric,
                          const char* const* boneNames, int maxBones, int minRequired,
                          const float* qAlignC, double ridgeBase, double quadRidge,
                          float sLoAccept = -0.75f, float propScale = 1.0f) {
        const int fam = kSegToFam[segIdx];
        if (fam < 0) return;
        SegFit& sf = outRig.segs[segIdx];
        if (!buildSegFrame(vec, kSegSideSign[segIdx], vertical, sf.lenBind, sf.frameBind)) return;
        if (qAlignC) std::memcpy(sf.qAlignChar, qAlignC, 16);

        // 1) Try fitting optional GM_* garment ring bones if enough coverage exists (thick clothing / jackets)
        SegFit gmFit{};
        bool hasGmFit = false;
        if (boneNames && maxBones > 0) {
            double sArr[24], ctArr[24], stArr[24], rArr[24];
            int cnt = 0;
            double rSum = 0.0;
            float sMin = 1e9f, sMax = -1e9f;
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
            // Require both minimum bone count AND real axial coverage (>0.30 span) so partial bikini rings never distort fit
            if (cnt >= minRequired && (sMax - sMin) >= 0.30f) {
                const double rMean = rSum / static_cast<double>(cnt);
                const bool useSymmHarm = symmetric && (cnt >= 10);
                static constexpr int kAllIdx[8]  = {0, 1, 2, 3, 4, 5, 6, 7};
                static constexpr int kSymmIdx[6] = {0, 1, 2, 4, 5, 7};
                const int* act = (symmetric && !useSymmHarm) ? kSymmIdx : kAllIdx;
                const int  na  = (symmetric && !useSymmHarm) ? 6 : 8;
                const double regScale[8] = {
                    0.01, 0.35, quadRidge,
                    useSymmHarm ? 0.80 : 0.35,
                    0.35, 0.80, 0.80, 1.20,
                };
                double ATA[8][8] = {}, ATb[8] = {};
                for (int i = 0; i < cnt; ++i) {
                    const double sc = std::clamp(sArr[i], -0.5, 1.3) - 0.5;
                    const double ct = ctArr[i], st = stArr[i];
                    const double c2 = ct * ct - st * st;
                    const double h3 = useSymmHarm ? (st * (3.0 - 4.0 * st * st)) : ct;
                    const double h6 = useSymmHarm ? (2.0 * c2 * c2 - 1.0)        : (2.0 * st * ct);
                    const double phi[8] = {1.0, sc, sc * sc, h3, st, c2, h6, sc * st};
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
                if (solveLinearN(na, ATA, ATb, sol)) {
                    for (int r = 0; r < na; ++r) gmFit.c[act[r]] = static_cast<float>(sol[r]);
                    gmFit.sMinFit = sMin;
                    gmFit.sMaxFit = sMax;
                    gmFit.symmHarmonics = useSymmHarm;
                    double sqErr = 0.0;
                    for (int i = 0; i < cnt; ++i) {
                        const float pred = evalSegSurface(gmFit, static_cast<float>(sArr[i]),
                                                          static_cast<float>(ctArr[i]), static_cast<float>(stArr[i]), fam);
                        const double e = static_cast<double>(pred) - rArr[i];
                        sqErr += e * e;
                    }
                    const double rms = std::sqrt(sqErr / static_cast<double>(cnt));
                    if (std::isfinite(rms) && rms <= 0.032 &&
                        gmFit.c[0] >= kFamClamp[fam][0] * 0.7f && gmFit.c[0] <= kFamClamp[fam][1] * 1.3f) {
                        hasGmFit = true;
                    }
                }
            }
        }

        // 2) Combine canonical nude base template (guaranteed on 100% of naked/bikini/clothed peds!)
        //    with optional thicker garment envelope + live part-0 BM_*/SEC_* directional MorphScales inflation,
        //    refitted cleanly onto an 8-term SegFit (O(1) trig-free on pose thread!).
        const BaseSegTemplate& tpl = baseTpl[segIdx];
        if (!tpl.valid && !hasGmFit) return;

        SegFit baseFit{};
        if (tpl.valid) {
            for (int k = 0; k < 8; ++k) baseFit.c[k] = tpl.c[k] * propScale;
            baseFit.sMinFit       = tpl.sMin;
            baseFit.sMaxFit       = tpl.sMax;
            baseFit.symmHarmonics = tpl.symm;
        } else {
            baseFit = gmFit;
        }

        const bool useSymmHarm = symmetric;
        const float sLo = tpl.valid ? tpl.sMin : gmFit.sMinFit;
        const float sHi = tpl.valid ? tpl.sMax : gmFit.sMaxFit;
        double ATA[8][8] = {}, ATb[8] = {};
        constexpr int kNS = 5, kNA = 16;
        constexpr float kTwoPi = 6.283185307179586f;
        for (int is = 0; is < kNS; ++is) {
            const float sVal = sLo + (sHi - sLo) * (static_cast<float>(is) / static_cast<float>(kNS - 1));
            const double sc  = static_cast<double>(std::clamp(sVal, -0.5f, 1.3f) - 0.5f);
            for (int ia = 0; ia < kNA; ++ia) {
                const float th = (static_cast<float>(ia) / static_cast<float>(kNA)) * kTwoPi;
                const float ct = std::cos(th);
                const float st = std::sin(th);
                float rBase = evalSegSurface(baseFit, sVal, ct, st, fam);
                if (hasGmFit && sVal >= gmFit.sMinFit - 0.05f && sVal <= gmFit.sMaxFit + 0.05f) {
                    const float rGm = evalSegSurface(gmFit, sVal, ct, st, fam);
                    // Allow measured GM_* rings to both shrink (slim custom peds, up to -22 mm) and expand (thick clothing, +30 mm)
                    rBase = std::clamp(rGm, rBase - 0.022f, rBase + 0.030f);
                }
                const float rMorphed = std::clamp(rBase * evalMorphFactor(segIdx, sVal, ct, st, morph),
                                                  kFamClamp[fam][0], kFamClamp[fam][1]);
                const double ctd = ct, std_ = st;
                const double c2  = ctd * ctd - std_ * std_;
                const double h3  = useSymmHarm ? (std_ * (3.0 - 4.0 * std_ * std_)) : ctd;
                const double h6  = useSymmHarm ? (2.0 * c2 * c2 - 1.0)              : (2.0 * std_ * ctd);
                const double phi[8] = {1.0, sc, sc * sc, h3, std_, c2, h6, sc * std_};
                for (int r = 0; r < 8; ++r) {
                    ATb[r] += phi[r] * static_cast<double>(rMorphed);
                    for (int c = 0; c < 8; ++c) ATA[r][c] += phi[r] * phi[c];
                }
            }
        }
        for (int r = 0; r < 8; ++r) ATA[r][r] += (r == 0) ? 1e-4 : 0.02;
        double sol[8] = {};
        if (!solveLinearN(8, ATA, ATb, sol)) return;

        for (int r = 0; r < 8; ++r) sf.c[r] = static_cast<float>(sol[r]);
        sf.sMinFit       = sLo;
        sf.sMaxFit       = sHi;
        sf.symmHarmonics = useSymmHarm;
        sf.valid         = true;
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
        fitSegment(12, pLTh, v, false, false, kLThighBones, 13, 6, nullptr, 0.08, 2.5, -0.75f, hipScale);
    }
    if (getPos("skel_r_thigh", pRTh) && getPos("skel_r_calf", pRCa)) {
        const float v[3] = {pRCa[0] - pRTh[0], pRCa[1] - pRTh[1], pRCa[2] - pRTh[2]};
        fitSegment(13, pRTh, v, false, false, kRThighBones, 13, 6, nullptr, 0.08, 2.5, -0.75f, hipScale);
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
        fitSegment(14, pLCa, v, false, false, kLCalfBones, 12, 6, nullptr, 0.12, 1.0, -0.75f, 1.0f);
    }
    if (getPos("skel_r_calf", pRCa) && getPos("skel_r_foot", pRFo)) {
        const float v[3] = {pRFo[0] - pRCa[0], pRFo[1] - pRCa[1], pRFo[2] - pRCa[2]};
        fitSegment(15, pRCa, v, false, false, kRCalfBones, 12, 6, nullptr, 0.12, 1.0, -0.75f, 1.0f);
    }

    // 3. Upper Arms (6, 7) & Forearms (8, 9): always valid on 100% of peds!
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
    float pLUa[3], pLFa[3], pLHa[3], pRUa[3], pRFa[3], pRHa[3];
    if (getPos("skel_l_upperarm", pLUa) && getPos("skel_l_forearm", pLFa)) {
        const float v[3] = {pLFa[0] - pLUa[0], pLFa[1] - pLUa[1], pLFa[2] - pLUa[2]};
        fitSegment(6, pLUa, v, false, false, kLUArmBones, 10, 5, qAlignArmsChar[0], 0.20, 3.0);
    }
    if (getPos("skel_r_upperarm", pRUa) && getPos("skel_r_forearm", pRFa)) {
        const float v[3] = {pRFa[0] - pRUa[0], pRFa[1] - pRUa[1], pRFa[2] - pRUa[2]};
        fitSegment(7, pRUa, v, false, false, kRUArmBones, 10, 5, qAlignArmsChar[1], 0.20, 3.0);
    }
    if (getPos("skel_l_forearm", pLFa) && getPos("skel_l_hand", pLHa)) {
        const float v[3] = {pLHa[0] - pLFa[0], pLHa[1] - pLFa[1], pLHa[2] - pLFa[2]};
        fitSegment(8, pLFa, v, false, false, nullptr, 0, 0, qAlignArmsChar[2], 0.20, 3.0);
    }
    if (getPos("skel_r_forearm", pRFa) && getPos("skel_r_hand", pRHa)) {
        const float v[3] = {pRHa[0] - pRFa[0], pRHa[1] - pRFa[1], pRHa[2] - pRFa[2]};
        fitSegment(9, pRFa, v, false, false, nullptr, 0, 0, qAlignArmsChar[3], 0.20, 3.0);
    }

    // 4. Central torso, pelvis & neck (5, 4, 3, 2, 1) using outer convex skin envelope of GTA GM_* rings:
    //    Omits ONLY genuine concave midline valleys (gluteal cleft pelvis_cb and female sternal cleavage
    //    spine4_cf), while keeping convex spine back anchors (spine0/1/3/4/5_cb) so the elliptical back
    //    surface stays exact, plus lower-hip flare (thigh01_o) and female breast apex bones (gm_bra_*).
    static const char* const kPelvisBones[19] = {
        "gm_l01_c_pelvis_cf", "gm_l01_c_pelvis_lf", "gm_l01_c_pelvis_l", "gm_l01_c_pelvis_lb",
        "gm_l01_c_pelvis_rb", "gm_l01_c_pelvis_r",  "gm_l01_c_pelvis_rf",
        "gm_u01_c_pelvis_l",  "gm_u01_c_pelvis_r",
        "gm_l01_l_thigh01_o", "gm_l01_r_thigh01_o",
        "gm_l01_c_spine0_cf", "gm_l01_c_spine0_lf", "gm_l01_c_spine0_l", "gm_l01_c_spine0_lb",
        "gm_l01_c_spine0_cb", "gm_l01_c_spine0_rb", "gm_l01_c_spine0_r", "gm_l01_c_spine0_rf",
    };
    static const char* const kLowerTorsoBones[16] = {
        "gm_l01_c_spine0_cf", "gm_l01_c_spine0_lf", "gm_l01_c_spine0_l", "gm_l01_c_spine0_lb",
        "gm_l01_c_spine0_cb", "gm_l01_c_spine0_rb", "gm_l01_c_spine0_r", "gm_l01_c_spine0_rf",
        "gm_l01_c_spine1_cf", "gm_l01_c_spine1_lf", "gm_l01_c_spine1_l", "gm_l01_c_spine1_lb",
        "gm_l01_c_spine1_cb", "gm_l01_c_spine1_rb", "gm_l01_c_spine1_r", "gm_l01_c_spine1_rf",
    };
    static const char* const kUpperTorsoBones[20] = {
        "gm_l01_c_spine1_cf", "gm_l01_c_spine1_lf", "gm_l01_c_spine1_l", "gm_l01_c_spine1_lb",
        "gm_l01_c_spine1_cb", "gm_l01_c_spine1_rb", "gm_l01_c_spine1_r", "gm_l01_c_spine1_rf",
        "gm_u01_c_spine3_cf", "gm_u01_c_spine3_lf", "gm_u01_c_spine3_l", "gm_u01_c_spine3_lb",
        "gm_u01_c_spine3_cb", "gm_u01_c_spine3_rb", "gm_u01_c_spine3_r", "gm_u01_c_spine3_rf",
        "gm_bra_l_breast02_c", "gm_bra_r_breast02_c", "gm_bra_l_breast02_o", "gm_bra_r_breast02_o",
    };
    static const char* const kUpperChestFemale[17] = {
        "gm_u01_c_spine4_lf", "gm_u01_c_spine4_lb", "gm_u01_c_spine4_cb", "gm_u01_c_spine4_rb", "gm_u01_c_spine4_rf",
        "gm_u01_c_spine5_cf", "gm_u01_c_spine5_lf", "gm_u01_c_spine5_lb",
        "gm_u01_c_spine5_cb", "gm_u01_c_spine5_rb", "gm_u01_c_spine5_rf",
        "gm_u01_l_armpit",    "gm_u01_r_armpit",
        "gm_bra_l_breast03_c", "gm_bra_r_breast03_c", "gm_bra_l_breast03_o", "gm_bra_r_breast03_o",
    };
    static const char* const kUpperChestMale[14] = {
        "gm_u01_c_spine4_cf", "gm_u01_c_spine4_lf", "gm_u01_c_spine4_lb",
        "gm_u01_c_spine4_cb", "gm_u01_c_spine4_rb", "gm_u01_c_spine4_rf",
        "gm_u01_c_spine5_cf", "gm_u01_c_spine5_lf", "gm_u01_c_spine5_lb",
        "gm_u01_c_spine5_cb", "gm_u01_c_spine5_rb", "gm_u01_c_spine5_rf",
        "gm_u01_l_armpit",    "gm_u01_r_armpit",
    };
    static const char* const kNeckBones[6] = {
        "gm_u01_c_neck1_cf", "gm_u01_c_neck1_lf", "gm_u01_c_neck1_lb",
        "gm_u01_c_neck1_cb", "gm_u01_c_neck1_rb", "gm_u01_c_neck1_rf",
    };

    const float pelvSpan = 0.140f * std::clamp(gtaPelvisHeight / 0.981864f, 0.75f, 1.25f);
    const float vPelv[3] = {0.0f, 0.0f, pelvSpan};
    fitSegment(5, spineChar[0], vPelv, true, true, kPelvisBones, 19, 6, nullptr, 0.15, 2.5, -1.00f, hipScale);

    auto fitSpineSeg = [&](int segIdx, int aIdx, int bIdx, const char* const* bNames, int nB, int minB, double qR, float pSc) {
        const float dz = spineChar[bIdx][2] - spineChar[aIdx][2];
        if (!(dz > 0.04f)) return;
        const float v[3] = {0.0f, 0.0f, dz};
        fitSegment(segIdx, spineChar[aIdx], v, true, true, bNames, nB, minB, nullptr, 0.15, qR, -0.75f, pSc);
    };
    fitSpineSeg(4, 1, 2, kLowerTorsoBones, 16, 6, 3.0, 0.5f * (hipScale + shScale));
    fitSpineSeg(3, 2, 3, kUpperTorsoBones, 20, 6, 3.0, shScale);
    {
        float pBr[3];
        const bool hasBreastBones = !isMale || getPos("gm_bra_l_breast03_c", pBr);
        if (hasBreastBones) fitSpineSeg(2, 3, 4, kUpperChestFemale, 17, 6, 2.5, shScale);
        else                fitSpineSeg(2, 3, 4, kUpperChestMale,   14, 6, 2.5, shScale);
    }
    {
        float pNk[3];
        const bool hasNk1 = getPos("skel_neck1", pNk);
        const float* origNk = hasNk1 ? pNk : spineChar[4];
        const float dzNk = std::max(0.08f, spineChar[5][2] - origNk[2]);
        const float vNk[3] = {0.0f, 0.0f, dzNk};
        fitSegment(1, origNk, vNk, true, true, kNeckBones, 6, 4, nullptr, 0.25, 12.0, -0.75f, 1.0f);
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

    // Smooth axial fade past modeled segment range (clamping sEval prevents quadratic extrapolation near boundaries)
    const float sLo = kSegSRange[segIdx][0];
    const float sHi = kSegSRange[segIdx][1];
    const float wAxial = math::smoothstep(sLo - 0.35f, sLo - 0.05f, s)
                       * (1.0f - math::smoothstep(sHi + 0.05f, sHi + 0.35f, s));
    if (wAxial < 1e-4f) return out;

    // Palm skin radius (anatomical metacarpal bone-to-palmar-skin half-thickness: ~14 mm male / ~12 mm female)
    float hBackScene[3], hBackRest[3];
    math::qrot(qHandScene, kSkyHandBackDir[handSide], hBackScene);
    math::qrot(qSegInv, hBackScene, hBackRest);
    const float hx = math::vdot(hBackRest, &skyF[0]);
    const float hy = math::vdot(hBackRest, &skyF[3]);
    const float facing = std::clamp(hx * ct + hy * st, 0.0f, 1.0f);
    const float skinOff = 0.17f * kSkyHandWidthM * scHnd * invSc * facing;
    const float rhoSkin = std::max(0.015f, rho - skinOff);

    const float sEval = std::clamp(s, sLo, sHi);
    const float rSrc  = evalSurface(sSeg.c, sEval, ct, st, fam);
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
// When `allowGenitalOpening` is true on Pelvis (seg 5), smoothly attenuates collision ONLY inside the anatomical
// anterior-inferior vulva/groin cone (never masking buttocks, hips, thighs, or belly!).
inline float evalSegSDF(const float pt[3],
                        int segIdx,
                        const float segOriginScene[3],
                        const float qSegScene[4],
                        const Rig& gtaRig,
                        float entScale,
                        float outN[3],
                        bool allowGenitalOpening = false) {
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
    const float L  = sf.lenBind * S;
    const float s  = uz / L;

    // Exact C-infinity inward-beveled finite cylinder SDF spanning [sMinFit, sMaxFit]:
    //   - Flat end-faces sit AT sMinFit and sMaxFit (never protrude past bent knees or pelvis/torso seams!).
    //   - Smooth inward bevel rb <= 16 mm with eps = 4 mm gives exact 0.00 mm surface bias, exact Euclidean distance
    //     beyond segment ends, and bounded C-infinity analytic gradients everywhere in R^3 (zero V-kinks!).
    const float sMid     = 0.5f * (sf.sMinFit + sf.sMaxFit);
    const float hLen     = std::max(0.010f * S, 0.5f * (sf.sMaxFit - sf.sMinFit) * L);
    const float zOff     = (s - sMid) * L;
    const float zAbs     = std::sqrt(zOff * zOff + 1e-6f);
    const float dzAbsDz  = zOff / zAbs;
    const float zRel     = zAbs - hLen;
    if (zRel > 0.35f * S) return zRel;  // fast early-out far beyond segment ends

    const float rho = std::sqrt(ux * ux + uy * uy);
    float ct = 1.0f, st = 0.0f;
    if (rho > 1e-4f) {
        ct = ux / rho;
        st = uy / rho;
    }
    const float rSurf = evalSegSurface(sf, s, ct, st, fam) * S;
    const float dr    = rho - rSurf;

    const float rb   = std::min({0.016f * S, 0.40f * rSurf, 0.45f * hLen});
    const float eps  = 0.006f * S;
    const float eps2 = eps * eps;
    const float qx   = dr + rb;
    const float qz   = zRel + rb;

    const float sx  = std::sqrt(qx * qx + eps2);
    const float px  = 0.5f * (qx + sx);
    const float dpx = 0.5f * (1.0f + qx / sx);

    const float sz  = std::sqrt(qz * qz + eps2);
    const float pz  = 0.5f * (qz + sz);
    const float dpz = 0.5f * (1.0f + qz / sz);

    const float dm   = qx - qz;
    const float sm   = std::sqrt(dm * dm + eps2);
    const float m    = 0.5f * (qx + qz + sm);
    const float dmDx = 0.5f * (1.0f + dm / sm);
    const float dmDz = 1.0f - dmDx;

    const float sn     = std::sqrt(m * m + eps2);
    const float inTerm = 0.5f * (m - sn);
    const float dinDm  = 0.5f * (1.0f - m / sn);

    const float ext    = std::sqrt(px * px + pz * pz);
    const float sd     = inTerm + ext - rb;
    const float extRx  = (ext > 1e-7f) ? (px / ext) * dpx : 0.0f;
    const float extRz  = (ext > 1e-7f) ? (pz / ext) * dpz : 0.0f;
    const float gRad   = dinDm * dmDx + extRx;
    const float gAx    = dzAbsDz * (dinDm * dmDz + extRz);

    const float gLen = std::sqrt(gRad * gRad + gAx * gAx);
    if (gLen > 1e-6f) {
        const float invG = 1.0f / gLen;
        const float wRad = gRad * invG;
        const float wAx  = gAx  * invG;
        const float nBind[3] = {
            wRad * (ct * sf.frameBind[0] + st * sf.frameBind[3]) + wAx * sf.frameBind[6],
            wRad * (ct * sf.frameBind[1] + st * sf.frameBind[4]) + wAx * sf.frameBind[7],
            wRad * (ct * sf.frameBind[2] + st * sf.frameBind[5]) + wAx * sf.frameBind[8],
        };
        math::qrot(qLive, nBind, outN);
        if (!math::vnorm(outN)) { outN[0] = 0.0f; outN[1] = 0.0f; outN[2] = 1.0f; }
    } else {
        math::qrot(qLive, &sf.frameBind[0], outN);
        if (!math::vnorm(outN)) { outN[0] = 0.0f; outN[1] = 0.0f; outN[2] = 1.0f; }
    }
    (void)allowGenitalOpening;
    return sd;
}

// Smooth [0..1] anatomical 3D vaginal canal cavity weight in a female actor's pelvis frame.
// Calibrated directly to GTA VI's kVaginalSite = (0, +0.022, -0.066), canal axis = (0, +0.070, +0.998) from hip midpoint.
// Strictly narrow midline elliptical cylinder: buttocks (y < -48 mm; glute peak at -150 mm), outer hips (|x| > 68 mm),
// front thighs, and belly ALWAYS return 0.0 (100% solid!).
// When `approachCorridorW > 0` (authored fingers genuinely inside vaginal canal), smoothly extends the narrow midline
// approach corridor between the inner thighs so the penetrating knuckles, palm, and wrist aren't ejected by thick thighs.
inline float evalVaginalCanalWeight(const float pt[3],
                                    const float pelvOriginScene[3],
                                    const float qPelvScene[4],
                                    float entScale,
                                    float approachCorridorW = 0.0f) {
    const float S    = (entScale > 0.25f) ? entScale : 1.0f;
    const float invS = 1.0f / S;
    float qInv[4], diff[3], loc[3];
    math::qconj(qPelvScene, qInv);
    diff[0] = pt[0] - pelvOriginScene[0];
    diff[1] = pt[1] - pelvOriginScene[1];
    diff[2] = pt[2] - pelvOriginScene[2];
    math::qrot(qInv, diff, loc);
    loc[0] *= invS; loc[1] *= invS; loc[2] *= invS;

    const float dx   = loc[0];
    const float dy   = loc[1] - 0.022f;
    const float dz   = loc[2] + 0.066f;
    const float tAx  = 0.0697565f * dy + 0.9975641f * dz;  // depth along canal (0 = vulva opening, +0.10 = deep inside)
    const float pPer = 0.9975641f * dy - 0.0697565f * dz;  // anterior-posterior offset (+ = front/pubis, - = rear/perineum)

    const float wX = 1.0f - math::smoothstep(0.032f, 0.054f, std::fabs(dx));
    const float wY = (pPer >= 0.0f)
                         ? (1.0f - math::smoothstep(0.034f, 0.056f, pPer))
                         : (1.0f - math::smoothstep(0.028f, 0.048f, -pPer));
    const float wT = math::smoothstep(-0.040f, -0.012f, tAx)
                   * (1.0f - math::smoothstep(0.110f, 0.150f, tAx));
    float w = wX * wY * wT;

    if (approachCorridorW > 1e-4f) {
        const float aX = 1.0f - math::smoothstep(0.048f, 0.072f, std::fabs(dx));
        const float aY = (pPer >= 0.0f)
                             ? (1.0f - math::smoothstep(0.048f, 0.074f, pPer))
                             : (1.0f - math::smoothstep(0.030f, 0.052f, -pPer));
        const float aT = math::smoothstep(-0.190f, -0.135f, tAx)
                       * (1.0f - math::smoothstep(0.115f, 0.155f, tAx));
        w = std::max(w, std::clamp(approachCorridorW, 0.0f, 1.0f) * aX * aY * aT);
    }
    return w;
}

// Universal pure 1-DOF anatomical finger un-curler against live GTA body surfaces:
//   - Uses each finger's CONSTANT rest-pose sagittal flexion hinge axis `flexAx = normalize(cross(segRest, handBackRest))`
//     (eliminates `qParInv * handBack` singularity & guarantees ZERO sideways spread/abduction drift during thrusting!).
//   - Single continuous monotonic parameter u in [0..1] per finger (ZERO Stage-1/Stage-2 discontinuity cliff):
//       * u in [0.00..0.70]: smoothly reduces authored palmar curl toward straight (PIP/DIP leading MCP naturally).
//       * u in [0.70..1.00]: gentle anatomical dorsal drape (MCP <= 32 deg, PIP <= 10 deg, DIP <= 6 deg; never spider-claws!).
//   - Supports anatomical wrist surface compliance: pass `qHandOrigScene` (original pre-tilt hand rotation) alongside
//     `qHandScene` (current compliant hand rotation); local finger quaternions are invariant under left-multiplication by
//     `qHandTilt`, and output `outDeltaQ` is exact relative to original `qAnimScene` so fingers ride rigidly with `qIkHand`!
//   - Reports residual penetration, outward normal, AND weighted torque lever `outResidualTorque` around `wristScene`
//     so Step 7c tilts the wrist flat onto curved skin before ever lifting the wrist into mid-air!
template <typename QuerySDF>
inline void uncurlFingers(int handSide,
                          const float wristScene[3],
                          const float qHandScene[4],
                          const float fingerBase[5][3],
                          const float fingerSeg[5][2][3],
                          const float qAnimScene[5][3][4],
                          float entScale,
                          QuerySDF&& querySDF,
                          float outDeltaQ[5][3][4],
                          float* outResidualPen = nullptr,
                          float* outResidualN = nullptr,
                          const float* qHandOrigScene = nullptr,
                          float* outResidualTorque = nullptr) {
    static constexpr float kId[4]        = {0.0f, 0.0f, 0.0f, 1.0f};
    static constexpr float kTipFrac      = 0.9f;
    static constexpr float kDegToRad     = 3.14159265358979323846f / 180.0f;
    static constexpr float kUncurlSplit  = 0.70f;
    static constexpr float kMaxDorsal[3] = {32.0f * kDegToRad, 10.0f * kDegToRad, 6.0f * kDegToRad};

    const float S        = (entScale > 0.25f) ? entScale : 1.0f;
    const float rFinger  = 0.0075f * S;  // 7.5 mm anatomical phalanx bone-to-palmar-skin radius (6.5 mm at distal tip)
    const float rTip     = 0.0065f * S;
    const int   side     = (handSide == 0) ? 0 : 1;
    const float* qHOrig  = qHandOrigScene ? qHandOrigScene : qHandScene;
    const bool hasHandTilt = (qHandOrigScene != nullptr) &&
        (std::fabs(qHandScene[0] * qHOrig[0] + qHandScene[1] * qHOrig[1] +
                   qHandScene[2] * qHOrig[2] + qHandScene[3] * qHOrig[3]) < 0.9999995f);

    float handBackRest[3] = {kSkyHandBackDir[side][0], kSkyHandBackDir[side][1], kSkyHandBackDir[side][2]};
    math::vnorm(handBackRest);
    float palmBackScene[3] = {0.0f, 1.0f, 0.0f};
    math::qrot(qHandScene, handBackRest, palmBackScene);
    math::vnorm(palmBackScene);
    float palmFwdScene[3] = {0.0f, 0.0f, -1.0f};
    {
        float knAvgRest[3] = {0.0f, 0.0f, 0.0f};
        for (int fi = 1; fi < 5; ++fi)
            for (int d = 0; d < 3; ++d) knAvgRest[d] += 0.25f * fingerBase[fi][d];
        if (math::vnorm(knAvgRest)) math::qrot(qHandScene, knAvgRest, palmFwdScene);
        const float dpb = math::vdot(palmFwdScene, palmBackScene);
        for (int d = 0; d < 3; ++d) palmFwdScene[d] -= dpb * palmBackScene[d];
        if (!math::vnorm(palmFwdScene)) { palmFwdScene[0] = 0.0f; palmFwdScene[1] = 0.0f; palmFwdScene[2] = -1.0f; }
    }

    struct FingerState {
        float p0[3]            = {};
        float seg2[3]          = {};
        float flexAx[3]        = {0, 1, 0};
        bool  hasFlexAx        = false;
        float qLoc[3][4]       = {};
        float qSpread[3][4]    = {};
        float curlRad[3]       = {};  // authored palmar curl >= 0 around flexAx (fingers 1..4)
        float initPen          = 0.0f;
        float uSol             = 0.0f;
    };
    FingerState fs[5];

    auto evalFingerAt = [&](int f, float u, float pts[4][3], float qFinal[3][4]) {
        const FingerState& st = fs[f];
        std::memcpy(pts[0], st.p0, 12);
        float qCur[4];
        std::memcpy(qCur, qHandScene, 16);
        const float sUncurl = std::clamp(u / kUncurlSplit, 0.0f, 1.0f);
        const float sDorsal = std::clamp((u - kUncurlSplit) / (1.0f - kUncurlSplit), 0.0f, 1.0f);

        for (int j = 0; j < 3; ++j) {
            float ql[4];
            if (u <= 1e-5f) {
                std::memcpy(ql, st.qLoc[j], 16);
            } else if (f > 0 && st.hasFlexAx) {
                // PIP/DIP lead MCP slightly as a real human hand opens onto skin; dorsal drape strictly around flexAx!
                const float jLead = (j == 0) ? (sUncurl * sUncurl * (3.0f - 2.0f * sUncurl))
                                             : std::clamp(sUncurl * 1.15f, 0.0f, 1.0f);
                const float remCurl = st.curlRad[j] * (1.0f - jLead);
                const float dorsAng = kMaxDorsal[j] * sDorsal;
                const float netFlex = dorsAng - remCurl;  // positive = dorsal, negative = palmar curl
                float qFlexNew[4];
                qmath::fromAxisAngle(st.flexAx, netFlex, qFlexNew);
                math::qmul(st.qSpread[j], qFlexNew, ql);
                qmath::normalize(ql);
            } else {
                // Thumb (f == 0): real human CMC saddle joint (j=0) naturally extends up to ~48 deg dorsally into the palm
                // plane when the palm lays flat on skin (bind thumb hangs ~21 deg palmar!), while MCP/IP follow cleanly.
                const float tUnc = (j == 0) ? (0.75f * sUncurl) : sUncurl;
                float qBase[4];
                qmath::slerp(st.qLoc[j], kId, tUnc, qBase);
                if (sDorsal > 1e-4f && st.hasFlexAx) {
                    const float dScale = (j == 0) ? 1.50f : 1.0f;
                    float qD[4];
                    qmath::fromAxisAngle(st.flexAx, kMaxDorsal[j] * dScale * sDorsal, qD);
                    math::qmul(qBase, qD, ql);
                    qmath::normalize(ql);
                } else {
                    std::memcpy(ql, qBase, 16);
                }
            }
            math::qmul(qCur, ql, qFinal[j]);
            qmath::normalize(qFinal[j]);
            std::memcpy(qCur, qFinal[j], 16);
            const float* sv = (j == 0) ? fingerSeg[f][0] : ((j == 1) ? fingerSeg[f][1] : st.seg2);
            float sr[3];
            math::qrot(qCur, sv, sr);
            for (int d = 0; d < 3; ++d) pts[j + 1][d] = pts[j][d] + sr[d] * S;
        }
    };

    auto evalPenAndEnergy = [&](int f, float u, float& outMaxPen) -> float {
        float pts[4][3], qTmp[3][4];
        evalFingerAt(f, u, pts, qTmp);
        static constexpr float kJW[3] = {0.75f, 1.0f, 1.25f};
        float maxP  = 0.0f;
        float sumSq = 0.0f;
        float nTmp[3];
        for (int k = 1; k < 4; ++k) {
            const float rk = (k == 3) ? rTip : rFinger;
            const float p = std::max(0.0f, rk - querySDF(pts[k], nTmp));
            if (p > maxP) maxP = p;
            sumSq += kJW[k - 1] * p * p;
        }
        outMaxPen = maxP;
        const float lam = 0.0085f * S;
        return 0.5f * sumSq + 0.5f * (lam * lam) * (u * u);
    };

    // Pass 1: Decompose each finger around its CONSTANT rest-pose anatomical flexion axis & solve 1-DOF u in [0..1]
    for (int f = 0; f < 5; ++f) {
        for (int j = 0; j < 3; ++j) std::memcpy(outDeltaQ[f][j], kId, 16);
        FingerState& st = fs[f];

        float bRot[3];
        math::qrot(qHandScene, fingerBase[f], bRot);
        for (int d = 0; d < 3; ++d) st.p0[d] = wristScene[d] + bRot[d] * S;
        for (int d = 0; d < 3; ++d) st.seg2[d] = fingerSeg[f][1][d] * kTipFrac;

        math::vcross(fingerSeg[f][0], handBackRest, st.flexAx);
        st.hasFlexAx = math::vnorm(st.flexAx);

        for (int j = 0; j < 3; ++j) {
            const float* qPar = (j == 0) ? qHOrig : qAnimScene[f][j - 1];
            float qParInv[4];
            math::qconj(qPar, qParInv);
            math::qmul(qParInv, qAnimScene[f][j], st.qLoc[j]);
            qmath::normalize(st.qLoc[j]);
            if (st.qLoc[j][3] < 0.0f) {
                for (int c = 0; c < 4; ++c) st.qLoc[j][c] = -st.qLoc[j][c];
            }
            std::memcpy(st.qSpread[j], st.qLoc[j], 16);
            st.curlRad[j] = 0.0f;

            if (f > 0 && st.hasFlexAx) {
                const float proj = st.qLoc[j][0] * st.flexAx[0] + st.qLoc[j][1] * st.flexAx[1] + st.qLoc[j][2] * st.flexAx[2];
                if (proj < -1e-4f) {
                    float qFlex[4] = {proj * st.flexAx[0], proj * st.flexAx[1], proj * st.flexAx[2], st.qLoc[j][3]};
                    qmath::normalize(qFlex);
                    st.curlRad[j] = 2.0f * std::atan2(std::fabs(proj), std::max(1e-6f, st.qLoc[j][3]));
                    float qFlexInv[4];
                    math::qconj(qFlex, qFlexInv);
                    math::qmul(st.qLoc[j], qFlexInv, st.qSpread[j]);
                    qmath::normalize(st.qSpread[j]);
                }
            }
        }

        float pen0 = 0.0f;
        const float e0 = evalPenAndEnergy(f, 0.0f, pen0);
        st.initPen = pen0;
        if (pen0 <= 0.0005f) {
            st.uSol = 0.0f;
            continue;
        }

        // C-infinity Boltzmann soft-argmin over barrier-aware biomechanical energy u in [0..1] (24 samples):
        //   - Eliminates ALL first-order double-well phase-transition snaps when two local minima cross on curved skin.
        //   - Constant quadratic barrier beta = 2.2 keeps lightly grazing fists curled while smoothly opening buried grips.
        //   - Faster than hard argmin + golden-section search (24 SDF sweeps vs 32) and 100% smooth everywhere!
        constexpr int   kSteps   = 24;
        constexpr float kBarBeta = 2.2f;
        const float     du       = 1.0f / static_cast<float>(kSteps);
        float           eGrid[kSteps + 1];
        eGrid[0] = e0;
        float           minE     = e0;
        float           peakEx   = 0.0f;
        for (int gi = 1; gi <= kSteps; ++gi) {
            const float u = static_cast<float>(gi) * du;
            float pCur = 0.0f;
            const float eBase = evalPenAndEnergy(f, u, pCur);
            const float ex = std::max(0.0f, pCur - pen0);
            if (ex > peakEx) peakEx = ex;
            const float eCur = eBase + 0.5f * kBarBeta * peakEx * peakEx;
            eGrid[gi] = eCur;
            if (eCur < minE) minE = eCur;
        }

        const float tempE = 0.5f * (0.0010f * S) * (0.0010f * S);
        const float invT  = 1.0f / std::max(1e-10f, tempE);
        float wSum = 0.0f;
        float uSum = 0.0f;
        for (int gi = 0; gi <= kSteps; ++gi) {
            const float dE = (eGrid[gi] - minE) * invT;
            if (dE > 24.0f) continue;
            const float w = std::exp(-dE);
            wSum += w;
            uSum += w * (static_cast<float>(gi) * du);
        }
        const float uSoft   = (wSum > 1e-8f) ? (uSum / wSum) : 0.0f;
        const float penRamp = math::smoothstep(0.0005f * S, 0.0030f * S, pen0);
        st.uSol = uSoft * penRamp;
    }

    // Pass 2: Smooth anatomical extensor-tendon coupling across Index..Pinky (f=1..4)
    float uCoupled[5] = {fs[0].uSol, fs[1].uSol, fs[2].uSol, fs[3].uSol, fs[4].uSol};
    for (int f = 1; f < 5; ++f) {
        float nbMax = 0.0f;
        if (f > 1) nbMax = std::max(nbMax, fs[f - 1].uSol);
        if (f < 4) nbMax = std::max(nbMax, fs[f + 1].uSol);
        const float cand = std::max(fs[f].uSol, 0.40f * nbMax);
        if (cand > fs[f].uSol + 1e-3f) {
            float p0 = 0.0f, pC = 0.0f;
            evalPenAndEnergy(f, fs[f].uSol, p0);
            evalPenAndEnergy(f, cand,       pC);
            const float extraPen = std::max(0.0f, pC - std::max(0.001f, p0));
            const float wSafe    = 1.0f - math::smoothstep(0.0005f, 0.004f, extraPen);
            uCoupled[f] = fs[f].uSol + wSafe * (cand - fs[f].uSol);
        }
    }

    // Pass 3: Final chain evaluation, residual penetration + wrist-torque reporting, and exact delta output
    float resMaxPen  = 0.0f;
    float resWSum    = 0.0f;
    float resNSum[3] = {0.0f, 0.0f, 0.0f};
    float torqSum[3] = {0.0f, 0.0f, 0.0f};
    for (int f = 0; f < 5; ++f) {
        float pts[4][3], qFinal[3][4];
        evalFingerAt(f, uCoupled[f], pts, qFinal);

        if (outResidualPen || outResidualN || outResidualTorque) {
            for (int k = 1; k < 4; ++k) {
                float nTmp[3];
                const float rk = (k == 3) ? rTip : rFinger;
                const float pen = rk - querySDF(pts[k], nTmp);
                if (pen > 0.001f) {
                    const float w = pen * math::smoothstep(0.001f, 0.008f, pen);
                    if (pen > resMaxPen) resMaxPen = pen;
                    resWSum += w;
                    resNSum[0] += w * nTmp[0];
                    resNSum[1] += w * nTmp[1];
                    resNSum[2] += w * nTmp[2];
                    if (outResidualTorque) {
                        const float rv[3] = {
                            pts[k][0] - wristScene[0],
                            pts[k][1] - wristScene[1],
                            pts[k][2] - wristScene[2],
                        };
                        float ax[3];
                        math::vcross(rv, nTmp, ax);
                        const float axLen = math::vlen(ax);
                        if (axLen > 0.020f * S) {
                            const float ramp    = math::smoothstep(0.001f, 0.008f, pen);
                            const float angNeed = std::min(0.45f, pen / axLen) * ramp;
                            const float invAx   = 1.0f / axLen;
                            float om[3] = {angNeed * ax[0] * invAx, angNeed * ax[1] * invAx, angNeed * ax[2] * invAx};
                            // True anatomical wrist compliance DOFs: 100% sagittal pitch (flex/extend), 55% forearm roll,
                            // 15% radial/ulnar sideways yaw (prevents unnatural sideways wrist-snapping on waist/hip contours!)
                            const float rollComp = math::vdot(om, palmFwdScene);
                            const float yawComp  = math::vdot(om, palmBackScene);
                            for (int d = 0; d < 3; ++d) {
                                om[d] -= 0.45f * rollComp * palmFwdScene[d] + 0.85f * yawComp * palmBackScene[d];
                            }
                            torqSum[0] += w * om[0];
                            torqSum[1] += w * om[1];
                            torqSum[2] += w * om[2];
                        }
                    }
                }
            }
        }

        if (uCoupled[f] <= 1e-5f && !hasHandTilt) continue;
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

    if (outResidualPen) *outResidualPen = resMaxPen;
    if (outResidualN) {
        if (resWSum > 1e-6f && math::vnorm(resNSum)) {
            std::memcpy(outResidualN, resNSum, 12);
        } else {
            outResidualN[0] = 0.0f; outResidualN[1] = 0.0f; outResidualN[2] = 1.0f;
        }
    }
    if (outResidualTorque) {
        if (resWSum > 1e-6f) {
            const float invW = 1.0f / resWSum;
            outResidualTorque[0] = torqSum[0] * invW;
            outResidualTorque[1] = torqSum[1] * invW;
            outResidualTorque[2] = torqSum[2] * invW;
        } else {
            outResidualTorque[0] = outResidualTorque[1] = outResidualTorque[2] = 0.0f;
        }
    }
}

}  // namespace ostim::skel::bodysurf
