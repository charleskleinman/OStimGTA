// src/hair_bald_fix.h — Strand-hair head-tilt baldness fixer (ShieldStrong physics mode)
// for GTA VI 1.0.2.1 (VODKA / ViceHook).
//
// Keeps GPU strand-hair simulation (smh_sim) 100% active while preventing loose/unpinned hair
// from exposing the dark scalp on bent-over / tilted / inverted heads:
//   1. Post-CollectHairColliders (0x0518B610, chained right after hair_floor_collider.h):
//      - Reads Frame-N SKEL_Head (0x34C53E77) live from crSkeleton* (post-IK / post-OStim pose)
//        and exact world-gravity head tilt via CPed + 0x40.
//      - Strictly preserves OStimGTA / HairPhysics 30 m floor sphere(s) at index 0.
//      - Positively inflates existing engine head capsules, raises crown friction to 1.0, and
//        clamps swept motion (prevPos / prevRot) to suppress sharp-turn impulses.
//      - Injects two rotationally-invariant Frame-N SKEL_Head-locked anatomical shield spheres
//        (Cranium Dome + Occiput/Nape Shield) directly after any floor sphere(s), cloning an
//        authentic engine body capsule for layers/typeBits.
//   2. Post-smhGroomInstance::UpdateBBox (0x04EDDD90 + PackBBox 0x04EDE010):
//      - Monotonically expands the FP16 quantization AABB for all peds so loose hanging/tilted
//        strands never clamp against tight attach-bone box walls.
#pragma once

#include "addr_resolver.h"
#include "hair_floor_collider.h"
#include "hook_stub.h"
#include "smh_hooks.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ostim::hair_fix {

static constexpr float    kPi            = 3.14159265358979323846f;
static constexpr float    kDeg2Rad       = kPi / 180.0f;
static constexpr float    kRad2Deg       = 180.0f / kPi;
static constexpr uint32_t kHashSkelHead  = 0x34C53E77u;  // verified at 0x003B0180:627
static constexpr uint32_t kImageSize     = 0x0B06D000u;  // GTA VI 1.0.2.1
static constexpr uint32_t kBoneIndexRva  = 0x000746E0u;  // GetBoneIndexById(crSkeleton*, uint32_t hash, int* outIdx)
static constexpr uint32_t kMaxFaults     = 8u;

static constexpr uint8_t kBoneIndexOrig[16] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38
};

// Self-calibrating proportional skull-collider parameters (zero effect when upright; adapts to any skull on tilt).
struct Params {
    static constexpr float kCraniumUpOffset      =  0.058f;
    static constexpr float kCraniumFwdOffset     = -0.020f;
    static constexpr float kOcciputUpOffset      =  0.036f;
    static constexpr float kOcciputFwdOffset     = -0.050f;
    static constexpr float kFallbackNativeRadius =  0.092f;  // Used only if a ped has zero native head capsules
    static constexpr float kHeadMatchRadius      =  0.220f;
    static constexpr float kUprightScaleAdd      =  0.00f;   // 0% when upright (vanilla hair untouched in idle/walk)
    static constexpr float kTiltedScaleAdd       =  0.18f;   // +18% on each native head capsule at full tilt
    static constexpr float kShieldMinTiltFactor  =  0.05f;   // Only inject backup shields once head tilts past ~28 deg
    static constexpr float kShieldStartScale     =  0.90f;   // Starts inside native skull for pop-free fade-in
    static constexpr float kShieldFullScale      =  1.14f;   // Reaches 1.14x measured native skull at full tilt
    static constexpr float kMaxInflatedRadius    =  0.155f;
    static constexpr float kTiltStartDeg         = 22.0f;    // Ignore normal idle/breathing head nods (0..22 deg)
    static constexpr float kTiltFullDeg          = 75.0f;
    static constexpr float kMaxPosStep           =  0.060f;
    static constexpr float kMaxRotStepDeg        = 20.0f;
    static constexpr float kSkelMargin           =  0.250f;
    static constexpr float kHeadMarginUpright    =  0.380f;
    static constexpr float kHeadMarginTilted     =  0.600f;
    static constexpr float kDownwardBias         =  0.180f;
    static constexpr float kMaxBoxSpan           =  3.20f;
};

struct alignas(16) SkelBoneTransform {
    float rot[4];    // +0x00 xyzw
    float pos[4];    // +0x10 xyz_
    float scale[4];  // +0x20 xyz_
};
static_assert(sizeof(SkelBoneTransform) == 0x30, "SkelBoneTransform stride must be 0x30 bytes");

struct RawBoneData {
    float     defRot[4];      // +0x00
    float     defTrans[3];    // +0x10
    uint32_t  boneId;         // +0x1C
    float     defScale[3];    // +0x20
    uint32_t  pad2C;          // +0x2C
    uintptr_t namePtr;        // +0x30
    uint64_t  pad38;          // +0x38
    uint32_t  dofs;           // +0x40
    uint16_t  pad44;          // +0x44
    int16_t   parentIndex;    // +0x46
    uint16_t  index;          // +0x48
    uint8_t   pad4A[6];       // +0x4A..0x4F
};
static_assert(sizeof(RawBoneData) == 0x50, "RawBoneData stride must be 0x50 bytes");

// ============================================================================
//  Pure Quaternion & Vector Math
// ============================================================================
inline bool isFinite3(const float v[3]) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline bool isFinite4(const float v[4]) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && std::isfinite(v[3]);
}

inline float vec3Dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline float vec3DistSq(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

inline float vec3Dist(const float a[3], const float b[3]) {
    return std::sqrt(vec3DistSq(a, b));
}

inline bool vec3Normalize(float v[3]) {
    if (!isFinite3(v)) {
        v[0] = 0.0f; v[1] = 0.0f; v[2] = 1.0f;
        return false;
    }
    const float lenSq = vec3Dot(v, v);
    if (!(lenSq > 1e-10f)) {
        v[0] = 0.0f; v[1] = 0.0f; v[2] = 1.0f;
        return false;
    }
    const float inv = 1.0f / std::sqrt(lenSq);
    v[0] *= inv; v[1] *= inv; v[2] *= inv;
    return true;
}

inline float quatDot(const float a[4], const float b[4]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

inline bool quatNormalize(float q[4]) {
    if (!isFinite4(q)) {
        q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
        return false;
    }
    const float n2 = quatDot(q, q);
    if (!(n2 > 1e-10f)) {
        q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
        return false;
    }
    const float inv = 1.0f / std::sqrt(n2);
    q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
    return true;
}

inline void quatConjugate(const float q[4], float out[4]) {
    out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3];
}

inline void quatMul(const float a[4], const float b[4], float out[4]) {
    const float ax = a[0], ay = a[1], az = a[2], aw = a[3];
    const float bx = b[0], by = b[1], bz = b[2], bw = b[3];
    out[0] = aw * bx + ax * bw + ay * bz - az * by;
    out[1] = aw * by - ax * bz + ay * bw + az * bx;
    out[2] = aw * bz + ax * by - ay * bx + az * bw;
    out[3] = aw * bw - ax * bx - ay * by - az * bz;
}

inline void quatRotateVec(const float q[4], const float v[3], float out[3]) {
    const float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    const float vx = v[0], vy = v[1], vz = v[2];
    const float tx = 2.0f * (qy * vz - qz * vy);
    const float ty = 2.0f * (qz * vx - qx * vz);
    const float tz = 2.0f * (qx * vy - qy * vx);
    out[0] = vx + qw * tx + (qy * tz - qz * ty);
    out[1] = vy + qw * ty + (qz * tx - qx * tz);
    out[2] = vz + qw * tz + (qx * ty - qy * tx);
}

inline float quatAngleRad(const float a[4], const float b[4]) {
    float qa[4] = {a[0], a[1], a[2], a[3]};
    float qb[4] = {b[0], b[1], b[2], b[3]};
    if (!quatNormalize(qa) || !quatNormalize(qb)) return 0.0f;
    const float d = std::clamp(std::fabs(quatDot(qa, qb)), 0.0f, 1.0f);
    return 2.0f * std::acos(d);
}

inline void quatSlerp(const float a[4], const float b[4], float t, float out[4]) {
    float qa[4] = {a[0], a[1], a[2], a[3]};
    float qb[4] = {b[0], b[1], b[2], b[3]};
    if (!quatNormalize(qa)) { std::memcpy(out, qb, 16); quatNormalize(out); return; }
    if (!quatNormalize(qb)) { std::memcpy(out, qa, 16); return; }
    t = std::clamp(t, 0.0f, 1.0f);
    float d = quatDot(qa, qb);
    if (d < 0.0f) {
        d = -d;
        for (int k = 0; k < 4; ++k) qb[k] = -qb[k];
    }
    if (d > 0.9995f) {
        for (int k = 0; k < 4; ++k) out[k] = qa[k] + t * (qb[k] - qa[k]);
        quatNormalize(out);
        return;
    }
    const float theta = std::acos(std::clamp(d, -1.0f, 1.0f));
    const float sinT  = std::sin(theta);
    const float w0    = std::sin((1.0f - t) * theta) / sinT;
    const float w1    = std::sin(t * theta) / sinT;
    for (int k = 0; k < 4; ++k) out[k] = w0 * qa[k] + w1 * qb[k];
    quatNormalize(out);
}

inline float smoothstep01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

inline void computeHeadBasisLocalFromBindRot(const float bindHeadObjRot[4],
                                             float       outHeadUpLocal[3],
                                             float       outHeadFwdLocal[3]) {
    float qb[4] = {bindHeadObjRot[0], bindHeadObjRot[1], bindHeadObjRot[2], bindHeadObjRot[3]};
    if (!quatNormalize(qb)) {
        outHeadUpLocal[0]  = 0.0f; outHeadUpLocal[1]  = 0.0f; outHeadUpLocal[2]  = 1.0f;
        outHeadFwdLocal[0] = 0.0f; outHeadFwdLocal[1] = 1.0f; outHeadFwdLocal[2] = 0.0f;
        return;
    }
    float qInv[4];
    quatConjugate(qb, qInv);
    const float zUp[3]  = {0.0f, 0.0f, 1.0f};
    const float yFwd[3] = {0.0f, 1.0f, 0.0f};
    quatRotateVec(qInv, zUp, outHeadUpLocal);
    quatRotateVec(qInv, yFwd, outHeadFwdLocal);
    vec3Normalize(outHeadUpLocal);
    vec3Normalize(outHeadFwdLocal);
}

inline float computeHeadTiltRad(const float  curHeadObjRot[4],
                                const float  headUpLocal[3],
                                const float* entityMat4x4 = nullptr) {
    float q[4] = {curHeadObjRot[0], curHeadObjRot[1], curHeadObjRot[2], curHeadObjRot[3]};
    if (!quatNormalize(q)) return 0.0f;
    float upL[3] = {headUpLocal[0], headUpLocal[1], headUpLocal[2]};
    if (!vec3Normalize(upL)) return 0.0f;

    float upObj[3];
    quatRotateVec(q, upL, upObj);
    vec3Normalize(upObj);

    float upRef[3] = {upObj[0], upObj[1], upObj[2]};
    if (entityMat4x4) {
        const float bx[3] = {entityMat4x4[0], entityMat4x4[1], entityMat4x4[2]};
        const float by[3] = {entityMat4x4[4], entityMat4x4[5], entityMat4x4[6]};
        const float bz[3] = {entityMat4x4[8], entityMat4x4[9], entityMat4x4[10]};
        if (isFinite3(bx) && isFinite3(by) && isFinite3(bz)) {
            const float lx2 = vec3Dot(bx, bx);
            const float ly2 = vec3Dot(by, by);
            const float lz2 = vec3Dot(bz, bz);
            if (lx2 > 0.04f && lx2 < 16.0f && ly2 > 0.04f && ly2 < 16.0f && lz2 > 0.04f && lz2 < 16.0f) {
                const float invX = 1.0f / std::sqrt(lx2);
                const float invY = 1.0f / std::sqrt(ly2);
                const float invZ = 1.0f / std::sqrt(lz2);
                upRef[0] = upObj[0] * bx[0] * invX + upObj[1] * by[0] * invY + upObj[2] * bz[0] * invZ;
                upRef[1] = upObj[0] * bx[1] * invX + upObj[1] * by[1] * invY + upObj[2] * bz[1] * invZ;
                upRef[2] = upObj[0] * bx[2] * invX + upObj[1] * by[2] * invY + upObj[2] * bz[2] * invZ;
                vec3Normalize(upRef);
            }
        }
    }

    const float cosTilt = std::clamp(upRef[2], -1.0f, 1.0f);
    return std::acos(cosTilt);
}

inline float computeTiltFactor(float tiltRad) {
    if (!std::isfinite(tiltRad) || tiltRad <= 0.0f) return 0.0f;
    const float deg = tiltRad * kRad2Deg;
    return smoothstep01((deg - Params::kTiltStartDeg) / (Params::kTiltFullDeg - Params::kTiltStartDeg));
}

// ============================================================================
//  Floor Protection, Swept Motion Clamp & Friction Encoding
// ============================================================================
inline bool isFloorSphereCollider(const hair::Collider& c) {
    if ((c.typeBits & hair::kShapeMask) != hair::kShapeCapsule) return false;
    if (!isFinite3(c.shape)) return false;
    return c.shape[0] > 0.50f || c.shape[1] > 0.50f;
}

inline bool isFloorOrNonHeadShape(const hair::Collider& c) {
    if ((c.typeBits & hair::kShapeMask) != hair::kShapeCapsule) return true;
    if (!isFinite3(c.shape) || !isFinite3(c.pos) || !isFinite4(c.rot)) return true;
    if (c.shape[0] <= 0.0f || c.shape[1] <= 0.0f || c.shape[2] < 0.0f) return true;
    if (isFloorSphereCollider(c)) return true;
    if (c.shape[0] > 0.35f || c.shape[1] > 0.35f || c.shape[2] > 0.40f) return true;
    return false;
}

inline bool isHeadRegionCapsule(const hair::Collider& c, const float headPos[3]) {
    if (isFloorOrNonHeadShape(c)) return false;
    if (!isFinite3(headPos)) return false;
    if (c.shape[0] < 0.025f || c.shape[1] < 0.025f) return false;
    if (c.shape[0] > 0.24f || c.shape[1] > 0.24f || c.shape[2] > 0.24f) return false;
    const float dist = vec3Dist(c.pos, headPos);
    return std::isfinite(dist) && dist <= Params::kHeadMatchRadius;
}

inline bool sanitizeSweptColliderMotion(float       prevPos[3],
                                        float       prevRot[4],
                                        const float curPos[3],
                                        const float curRot[4]) {
    bool modified = false;
    if (!isFinite3(curPos) || !isFinite4(curRot)) return false;

    if (!isFinite3(prevPos)) {
        std::memcpy(prevPos, curPos, 12);
        modified = true;
    } else {
        const float dx = prevPos[0] - curPos[0];
        const float dy = prevPos[1] - curPos[1];
        const float dz = prevPos[2] - curPos[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > Params::kMaxPosStep * Params::kMaxPosStep) {
            const float scale = Params::kMaxPosStep / std::sqrt(d2);
            prevPos[0] = curPos[0] + dx * scale;
            prevPos[1] = curPos[1] + dy * scale;
            prevPos[2] = curPos[2] + dz * scale;
            modified = true;
        }
    }

    float qCur[4] = {curRot[0], curRot[1], curRot[2], curRot[3]};
    if (!quatNormalize(qCur)) return modified;

    if (!isFinite4(prevRot) || quatDot(prevRot, prevRot) <= 1e-10f) {
        std::memcpy(prevRot, qCur, 16);
        return true;
    }
    float qPrev[4] = {prevRot[0], prevRot[1], prevRot[2], prevRot[3]};
    quatNormalize(qPrev);

    if (quatDot(qPrev, qCur) < 0.0f) {
        for (int k = 0; k < 4; ++k) qPrev[k] = -qPrev[k];
        modified = true;
    }

    const float maxRad = Params::kMaxRotStepDeg * kDeg2Rad;
    const float ang    = quatAngleRad(qPrev, qCur);
    if (ang > maxRad) {
        float clamped[4];
        quatSlerp(qCur, qPrev, maxRad / ang, clamped);
        if (quatDot(clamped, qCur) < 0.0f) {
            for (int k = 0; k < 4; ++k) clamped[k] = -clamped[k];
        }
        std::memcpy(prevRot, clamped, 16);
        modified = true;
    } else if (modified) {
        std::memcpy(prevRot, qPrev, 16);
    }
    return modified;
}

inline uint32_t raiseColliderFrictionFlags(uint32_t flags, float minFriction) {
    const float clamped = std::clamp(minFriction, 0.0f, 1.0f);
    const uint32_t targetByte = static_cast<uint32_t>(std::lround(clamped * 255.0f)) & 0xFFu;
    const uint32_t curByte    = (flags >> 8u) & 0xFFu;
    if (targetByte <= curByte) return flags;
    return (flags & ~0x0000FF00u) | (targetByte << 8u);
}

inline void computeDampedShieldPrevPos(const float curPos[3], const float* prevPos, float outPrev[3]) {
    if (!prevPos || !isFinite3(prevPos) || vec3Dist(prevPos, curPos) > 0.35f) {
        std::memcpy(outPrev, curPos, 12);
        return;
    }
    std::memcpy(outPrev, prevPos, 12);
    const float dx = outPrev[0] - curPos[0];
    const float dy = outPrev[1] - curPos[1];
    const float dz = outPrev[2] - curPos[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > Params::kMaxPosStep * Params::kMaxPosStep) {
        const float s = Params::kMaxPosStep / std::sqrt(d2);
        outPrev[0] = curPos[0] + dx * s;
        outPrev[1] = curPos[1] + dy * s;
        outPrev[2] = curPos[2] + dz * s;
    }
}

// ============================================================================
//  Lock-Free Caches (Zero heap allocation, worker-thread safe!)
// ============================================================================
struct SkelMeta {
    int16_t headBoneIdx     = -1;
    float   headUpLocal[3]  = {0.0f, 0.0f, 1.0f};
    float   headFwdLocal[3] = {0.0f, 1.0f, 0.0f};
    bool    hasHeadBasis    = false;
};

struct ShieldPrevState {
    float craniumPos[3] = {0.0f, 0.0f, 0.0f};
    float occiputPos[3] = {0.0f, 0.0f, 0.0f};
    bool  valid         = false;
};

class SkelMetaCache {
public:
    static constexpr size_t kSlots = 128;

    bool lookup(uintptr_t key, SkelMeta& out) const {
        if (key < 0x10000u) return false;
        const Slot& s = slots_[hashKey(key)];
        for (int attempt = 0; attempt < 3; ++attempt) {
            const uint32_t seq0 = s.seq.load(std::memory_order_acquire);
            if ((seq0 & 1u) != 0u) continue;
            if (s.key != key) return false;
            out = s.meta;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (s.seq.load(std::memory_order_relaxed) == seq0) return true;
        }
        return false;
    }

    void store(uintptr_t key, const SkelMeta& meta) {
        if (key < 0x10000u) return;
        Slot& s = slots_[hashKey(key)];
        uint32_t expected = s.seq.load(std::memory_order_relaxed);
        if ((expected & 1u) != 0u) return;
        if (!s.seq.compare_exchange_strong(expected, expected + 1u, std::memory_order_acq_rel)) return;
        s.key  = key;
        s.meta = meta;
        s.seq.store(expected + 2u, std::memory_order_release);
    }

    void clear() {
        for (size_t i = 0; i < kSlots; ++i) {
            slots_[i].seq.store(0u, std::memory_order_relaxed);
            slots_[i].key = 0;
        }
    }

private:
    struct Slot {
        std::atomic<uint32_t> seq{0};
        uintptr_t             key = 0;
        SkelMeta              meta{};
    };

    static size_t hashKey(uintptr_t k) {
        uint64_t x = static_cast<uint64_t>(k) >> 4;
        x ^= x >> 17;
        x *= 0xBF58476D1CE4E5B9ULL;
        x ^= x >> 31;
        return static_cast<size_t>(x) & (kSlots - 1u);
    }

    Slot slots_[kSlots];
};

class SkelTiltCache {
public:
    static constexpr size_t kSlots = 256;

    void record(uintptr_t skelKey, float worldTiltRad, uint32_t stamp) {
        if (skelKey < 0x10000u || !std::isfinite(worldTiltRad)) return;
        Slot& s = slots_[hashKey(skelKey)];
        uint32_t expected = s.seq.load(std::memory_order_relaxed);
        if ((expected & 1u) != 0u) return;
        if (!s.seq.compare_exchange_strong(expected, expected + 1u, std::memory_order_acq_rel)) return;
        s.key     = skelKey;
        s.tiltRad = worldTiltRad;
        s.stamp   = stamp;
        s.seq.store(expected + 2u, std::memory_order_release);
    }

    bool fetchFresh(uintptr_t skelKey, uint32_t curStamp, uint32_t maxAge, float& outTiltRad) const {
        if (skelKey < 0x10000u) return false;
        const Slot& s = slots_[hashKey(skelKey)];
        for (int attempt = 0; attempt < 3; ++attempt) {
            const uint32_t seq0 = s.seq.load(std::memory_order_acquire);
            if ((seq0 & 1u) != 0u) continue;
            if (s.key != skelKey) return false;
            const float t     = s.tiltRad;
            const uint32_t st = s.stamp;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (s.seq.load(std::memory_order_relaxed) == seq0) {
                if (curStamp >= st && (curStamp - st) <= maxAge) {
                    outTiltRad = t;
                    return true;
                }
                return false;
            }
        }
        return false;
    }

    void clear() {
        for (size_t i = 0; i < kSlots; ++i) {
            slots_[i].seq.store(0u, std::memory_order_relaxed);
            slots_[i].key = 0;
        }
    }

private:
    struct Slot {
        std::atomic<uint32_t> seq{0};
        uintptr_t             key     = 0;
        float                 tiltRad = 0.0f;
        uint32_t              stamp   = 0;
    };

    static size_t hashKey(uintptr_t k) {
        uint64_t x = static_cast<uint64_t>(k) >> 4;
        x ^= x >> 13;
        x *= 0x9E3779B97F4A7C15ULL;
        x ^= x >> 29;
        return static_cast<size_t>(x) & (kSlots - 1u);
    }

    Slot slots_[kSlots];
};

class ShieldPrevPosCache {
public:
    static constexpr size_t kSlots = 256;

    void record(uintptr_t compKey, const ShieldPrevState& st) {
        if (compKey < 0x10000u || !st.valid) return;
        Slot& s = slots_[hashKey(compKey)];
        uint32_t expected = s.seq.load(std::memory_order_relaxed);
        if ((expected & 1u) != 0u) return;
        if (!s.seq.compare_exchange_strong(expected, expected + 1u, std::memory_order_acq_rel)) return;
        s.key   = compKey;
        s.state = st;
        s.seq.store(expected + 2u, std::memory_order_release);
    }

    bool fetch(uintptr_t compKey, ShieldPrevState& out) const {
        if (compKey < 0x10000u) return false;
        const Slot& s = slots_[hashKey(compKey)];
        for (int attempt = 0; attempt < 3; ++attempt) {
            const uint32_t seq0 = s.seq.load(std::memory_order_acquire);
            if ((seq0 & 1u) != 0u) continue;
            if (s.key != compKey) return false;
            out = s.state;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (s.seq.load(std::memory_order_relaxed) == seq0) return out.valid;
        }
        return false;
    }

    void clear() {
        for (size_t i = 0; i < kSlots; ++i) {
            slots_[i].seq.store(0u, std::memory_order_relaxed);
            slots_[i].key = 0;
        }
    }

private:
    struct Slot {
        std::atomic<uint32_t> seq{0};
        uintptr_t             key = 0;
        ShieldPrevState       state{};
    };

    static size_t hashKey(uintptr_t k) {
        uint64_t x = static_cast<uint64_t>(k) >> 4;
        x ^= x >> 15;
        x *= 0xD6E8FEB86659FD93ULL;
        x ^= x >> 30;
        return static_cast<size_t>(x) & (kSlots - 1u);
    }

    Slot slots_[kSlots];
};

// ============================================================================
//  Global Runtime State & Diagnostics
// ============================================================================
inline std::atomic<bool>     g_enabled{true};
inline std::atomic<bool>     g_sceneActive{false};
inline std::atomic<uintptr_t> g_povHideHairSkelObj{0};  // Active First-Person POV actor's crSkeleton (culls strand-hair BBox)
inline void setSceneActive(bool active) { g_sceneActive.store(active, std::memory_order_relaxed); }

inline void setPovHideHairSkelObj(uintptr_t skelObj) {
    g_povHideHairSkelObj.store(skelObj, std::memory_order_release);
}
inline std::atomic<bool>     g_installed{false};
inline std::atomic<uint32_t> g_frameStamp{1};
inline uintptr_t             g_gameBase     = 0;
inline bool                  g_boneIdxValid = false;

inline SkelMetaCache         g_skelMetaCache;
inline SkelTiltCache         g_skelTiltCache;
inline ShieldPrevPosCache    g_shieldPrevCache;

struct Diagnostics {
    std::atomic<uint32_t> collectCalls{0};
    std::atomic<uint32_t> shieldsInjected{0};
    std::atomic<uint32_t> headExpanded{0};
    std::atomic<uint32_t> floorPreserved{0};
    std::atomic<uint32_t> collectFaults{0};
    std::atomic<uint32_t> lastMeasMm{0};
    std::atomic<uint32_t> lastOccMm{0};
    std::atomic<uint32_t> bboxCalls{0};
    std::atomic<uint32_t> bboxGrown{0};
    std::atomic<uint32_t> bboxFaults{0};
};
inline Diagnostics g_diag;

inline hooks::job_hook::Slot g_bboxSlot = {
    "__OSTIMGTA_HAIRBALDBBOX_STUB_V1",
    0x31584242484D534FULL,
    smh::kBBoxRva,
    sizeof(smh::kBBoxOrig),
    smh::kBBoxOrig,
    nullptr,
    &smh::build3ArgStub
};

inline bool plausiblePtr(uintptr_t p) {
    return p >= 0x10000u && p < 0x7FFFFFFF0000ULL;
}

inline bool inGameImage(uintptr_t a) {
    return g_gameBase != 0 && a >= g_gameBase && a < g_gameBase + kImageSize;
}

inline bool guardedPeek(uintptr_t addr, void* dst, size_t n) {
    if (!plausiblePtr(addr) || !dst || n == 0) return false;
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline int guardedGetBoneIndex(uintptr_t skelObj, uint32_t hash) {
    if (!g_boneIdxValid || !g_gameBase || !plausiblePtr(skelObj)) return -1;
    int idx = -1;
    __try {
        using Fn = bool(__fastcall*)(uintptr_t, uint32_t, int*);
        if (!reinterpret_cast<Fn>(g_gameBase + kBoneIndexRva)(skelObj, hash, &idx)) {
            idx = -1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        idx = -1;
    }
    return idx;
}

inline uintptr_t guardedGetSkelFromCPed(uintptr_t cped) {
    if (!plausiblePtr(cped) || !g_gameBase) return 0;
    __try {
        const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(cped);
        if (!inGameImage(vt)) return 0;
        const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(vt + 0xA8);
        if (!inGameImage(fn)) return 0;
        using GetSkelFn = uintptr_t(__fastcall*)(uintptr_t);
        const uintptr_t skel = reinterpret_cast<GetSkelFn>(fn)(cped);
        return plausiblePtr(skel) ? skel : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline bool guardedComputeHeadBasisLocal(uintptr_t skelObj,
                                         int       headBoneIdx,
                                         float     outUpLocal[3],
                                         float     outFwdLocal[3]) {
    outUpLocal[0]  = 0.0f; outUpLocal[1]  = 0.0f; outUpLocal[2]  = 1.0f;
    outFwdLocal[0] = 0.0f; outFwdLocal[1] = 1.0f; outFwdLocal[2] = 0.0f;
    if (!plausiblePtr(skelObj) || headBoneIdx < 0) return false;
    __try {
        const uint32_t n0 = *reinterpret_cast<const uint32_t*>(skelObj + 0x1D0);
        if (n0 == 0 || static_cast<uint32_t>(headBoneIdx) >= n0 || n0 > 2048u) return false;
        const uintptr_t sd = *reinterpret_cast<const uintptr_t*>(skelObj + 0x18);
        if (!plausiblePtr(sd)) return false;
        const uintptr_t bonesPtr = *reinterpret_cast<const uintptr_t*>(sd + 0x28);
        const uintptr_t parTab   = *reinterpret_cast<const uintptr_t*>(sd + 0x40);
        const uint16_t  numBones = *reinterpret_cast<const uint16_t*>(sd + 0x6C);
        if (!plausiblePtr(bonesPtr) || !plausiblePtr(parTab) ||
            static_cast<uint32_t>(headBoneIdx) >= numBones || numBones > 4096u) {
            return false;
        }

        int chain[24];
        int depth = 0;
        int cur   = headBoneIdx;
        while (cur >= 0 && cur < static_cast<int>(numBones) && depth < 24) {
            chain[depth++] = cur;
            const int16_t par = *reinterpret_cast<const int16_t*>(parTab + static_cast<size_t>(cur) * 2);
            if (par < 0 || par == cur || par >= static_cast<int16_t>(numBones)) break;
            cur = par;
        }
        if (depth == 0) return false;

        float qObj[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        for (int i = depth - 1; i >= 0; --i) {
            const RawBoneData* rb =
                reinterpret_cast<const RawBoneData*>(bonesPtr + static_cast<size_t>(chain[i]) * sizeof(RawBoneData));
            float qLocal[4] = {rb->defRot[0], rb->defRot[1], rb->defRot[2], rb->defRot[3]};
            if (!quatNormalize(qLocal)) return false;
            float qNext[4];
            quatMul(qObj, qLocal, qNext);
            quatNormalize(qNext);
            std::memcpy(qObj, qNext, 16);
        }

        computeHeadBasisLocalFromBindRot(qObj, outUpLocal, outFwdLocal);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool resolveSkelMeta(uintptr_t skelObj, SkelMeta& out) {
    if (!plausiblePtr(skelObj)) return false;
    uintptr_t sd = 0;
    if (!guardedPeek(skelObj + 0x18, &sd, sizeof(sd)) || !plausiblePtr(sd)) {
        sd = skelObj;
    }
    if (g_skelMetaCache.lookup(sd, out)) {
        return out.headBoneIdx >= 0;
    }

    SkelMeta m{};
    m.headBoneIdx = static_cast<int16_t>(guardedGetBoneIndex(skelObj, kHashSkelHead));
    if (m.headBoneIdx < 0) {
        g_skelMetaCache.store(sd, m);
        return false;
    }
    m.hasHeadBasis = guardedComputeHeadBasisLocal(skelObj, m.headBoneIdx, m.headUpLocal, m.headFwdLocal);
    g_skelMetaCache.store(sd, m);
    out = m;
    return true;
}

inline bool guardedReadBoneObjTransform(uintptr_t skelObj, int boneIdx, float outPos[3], float outRot[4]) {
    if (!plausiblePtr(skelObj) || boneIdx < 0) return false;
    __try {
        const uintptr_t buf   = *reinterpret_cast<const uintptr_t*>(skelObj);
        const int32_t   total = *reinterpret_cast<const int32_t*>(skelObj + 0x1D4);
        const int32_t   n     = *reinterpret_cast<const int32_t*>(skelObj + 0x1D8);
        if (!plausiblePtr(buf) || n <= 0 || n > 2048 || boneIdx >= total || total > 4096) return false;

        const uintptr_t remapBase = buf + static_cast<size_t>(n) * 0x60 + 0x30;
        const int16_t   slot      = *reinterpret_cast<const int16_t*>(remapBase + static_cast<size_t>(boneIdx) * 2);
        if (slot < 0 || slot >= n) return false;

        const uintptr_t objBase = buf + static_cast<size_t>(n) * 0x30 + 0x30;
        const auto*     bt      = reinterpret_cast<const SkelBoneTransform*>(objBase + static_cast<size_t>(slot) * 0x30);
        if (!isFinite4(bt->rot) || !isFinite3(bt->pos)) return false;
        if (!(std::fabs(bt->pos[0]) < 15.0f && std::fabs(bt->pos[1]) < 15.0f && std::fabs(bt->pos[2]) < 15.0f)) {
            return false;
        }
        std::memcpy(outRot, bt->rot, 16);
        std::memcpy(outPos, bt->pos, 12);
        return quatNormalize(outRot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool guardedReadCompOwner(uintptr_t comp, uintptr_t* outCPed, float outEntityMat[16], bool* outHasMat) {
    *outCPed   = 0;
    *outHasMat = false;
    if (!plausiblePtr(comp)) return true;
    __try {
        const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(comp + 0x08);
        if (!plausiblePtr(owner)) return true;
        const uintptr_t cped = *reinterpret_cast<const uintptr_t*>(owner);
        if (!plausiblePtr(cped)) return true;
        *outCPed = cped;
        std::memcpy(outEntityMat, reinterpret_cast<const void*>(cped + 0x40), 16 * sizeof(float));
        *outHasMat = true;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct FixPassStats {
    int floorPreserved  = 0;
    int headExpanded    = 0;
    int shieldsInjected = 0;
};

inline bool guardedApplyShieldStrong(uintptr_t              comp,
                                     const float            curHeadPos[3],
                                     const float            curHeadRot[4],
                                     const float            headUpLocal[3],
                                     const float            headFwdLocal[3],
                                     float                  tiltRad,
                                     const ShieldPrevState* prevShield,
                                     ShieldPrevState*       outNextShield,
                                     FixPassStats*          outStats) {
    *outStats = FixPassStats{};
    if (!plausiblePtr(comp)) return true;
    __try {
        auto& vec = *reinterpret_cast<hair::ColliderVec*>(comp + 0xC0);
        if (!vec.data || vec.count <= 0 || vec.count > 512 || vec.capacity < vec.count || vec.capacity > 4096) {
            return true;
        }

        const bool inScene = g_sceneActive.load(std::memory_order_relaxed);
        const float tf     = computeTiltFactor(tiltRad);
        if (!inScene && tf <= 1e-4f) {
            // Outside scenes with upright head (<= 22 deg): leave Rockstar's native hair colliders 100% untouched.
            return true;
        }
        // Inside active OStim scenes, rhythmic body motion pushes strands into the skull even at shallow tilt:
        // use the verified 1.12x..1.22x proportional outer-scalp fit; outside scenes ramp smoothly from 1.00x.
        const float scaleMult = inScene
                                    ? (1.12f + tf * 0.10f)
                                    : (1.0f + tf * Params::kTiltedScaleAdd);

        int floorPrefix = 0;
        while (floorPrefix < vec.count && isFloorSphereCollider(vec.data[floorPrefix])) {
            ++floorPrefix;
        }
        outStats->floorPreserved = floorPrefix;

        const hair::Collider* bodyTmpl = nullptr;
        const hair::Collider* anyTmpl  = nullptr;
        for (int i = 0; i < vec.count; ++i) {
            const hair::Collider& c = vec.data[i];
            if ((c.typeBits & hair::kShapeMask) != hair::kShapeCapsule) continue;
            if (!isFinite3(c.pos) || !isFinite3(c.shape)) continue;
            if (!anyTmpl) anyTmpl = &c;
            if (!isFloorSphereCollider(c)) {
                bodyTmpl = &c;
                break;
            }
        }

        // 1. Measure this ped's own native head capsules & expand them proportionally to their actual skull shape.
        float measuredSkullR = 0.0f;
        for (int i = 0; i < vec.count; ++i) {
            hair::Collider& c = vec.data[i];
            if (!isHeadRegionCapsule(c, curHeadPos)) continue;

            const float origRa = c.shape[0];
            const float origRb = c.shape[1];
            // Effective spherical radius of this native head capsule (accounts for capsule half-length shape[2]).
            const float effR   = std::max(origRa, origRb) + 0.35f * std::min(c.shape[2], 0.080f);
            if (effR > measuredSkullR && effR <= 0.145f) {
                measuredSkullR = effR;
            }

            const float newRa = (origRa < Params::kMaxInflatedRadius)
                                    ? std::min(Params::kMaxInflatedRadius, origRa * scaleMult)
                                    : origRa;
            const float newRb = (origRb < Params::kMaxInflatedRadius)
                                    ? std::min(Params::kMaxInflatedRadius, origRb * scaleMult)
                                    : origRb;
            if (newRa > origRa + 1e-6f || newRb > origRb + 1e-6f) {
                c.shape[0] = newRa;
                c.shape[1] = newRb;
                ++outStats->headExpanded;
            }
            c.flags = raiseColliderFrictionFlags(c.flags, 1.0f);
            sanitizeSweptColliderMotion(c.prevPos, c.prevRot, c.pos, c.rot);
        }

        // 2. Inject Frame-N SKEL_Head-locked Cranium + Occiput backup shields (always in-scene; only on tilt outside).
        if (!inScene && tf < Params::kShieldMinTiltFactor) return true;
        const hair::Collider* tmpl = bodyTmpl ? bodyTmpl : anyTmpl;
        if (!tmpl) return true;
        if (bodyTmpl && !(vec3Dist(bodyTmpl->pos, curHeadPos) < 2.5f)) return true;

        const int availSlots = vec.capacity - floorPrefix;
        if (availSlots <= 0) return true;

        float q[4] = {curHeadRot[0], curHeadRot[1], curHeadRot[2], curHeadRot[3]};
        quatNormalize(q);
        float U[3], F[3];
        quatRotateVec(q, headUpLocal, U);
        quatRotateVec(q, headFwdLocal, F);
        vec3Normalize(U);
        vec3Normalize(F);

        const float baseSkullR    = std::clamp((measuredSkullR >= 0.055f) ? measuredSkullR : Params::kFallbackNativeRadius,
                                               0.088f, 0.118f);
        float shieldMult;
        if (inScene) {
            shieldMult = 1.12f + tf * 0.07f;  // Verified 1.12x..1.19x outer-scalp fit for active scenes
        } else {
            const float shieldT = std::clamp((tf - Params::kShieldMinTiltFactor) / (1.0f - Params::kShieldMinTiltFactor), 0.0f, 1.0f);
            shieldMult = Params::kShieldStartScale + shieldT * (Params::kShieldFullScale - Params::kShieldStartScale);
        }
        const float craniumRadius = std::clamp(baseSkullR * shieldMult, 0.060f, Params::kMaxInflatedRadius);
        const float occiputRadius = std::clamp(baseSkullR * 1.06f * shieldMult, 0.055f, Params::kMaxInflatedRadius);
        g_diag.lastMeasMm.store(static_cast<uint32_t>(std::lround(measuredSkullR * 1000.0f)), std::memory_order_relaxed);
        g_diag.lastOccMm.store(static_cast<uint32_t>(std::lround(occiputRadius * 1000.0f)), std::memory_order_relaxed);
        const float skullScale    = baseSkullR / Params::kFallbackNativeRadius;
        float craniumPos[3], occiputPos[3];
        for (int k = 0; k < 3; ++k) {
            craniumPos[k] = curHeadPos[k] + (Params::kCraniumUpOffset * skullScale) * U[k]
                                          + (Params::kCraniumFwdOffset * skullScale) * F[k];
            occiputPos[k] = curHeadPos[k] + (Params::kOcciputUpOffset * skullScale) * U[k]
                                          + (Params::kOcciputFwdOffset * skullScale) * F[k];
        }

        // 1-frame linear velocity lead: CollectHairColliders can run 1 frame behind post-pose head motion;
        // leading the shield by (cur - prev) prevents the moving occiput from poking out behind the shield.
        float craniumLead[3] = {craniumPos[0], craniumPos[1], craniumPos[2]};
        float occiputLead[3] = {occiputPos[0], occiputPos[1], occiputPos[2]};
        if (prevShield && prevShield->valid && isFinite3(prevShield->craniumPos) && isFinite3(prevShield->occiputPos)) {
            auto applyLead = [](const float cur[3], const float prev[3], float out[3]) {
                float dx = cur[0] - prev[0];
                float dy = cur[1] - prev[1];
                float dz = cur[2] - prev[2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > 1e-10f && d2 < 0.04f * 0.04f) {  // Ignore teleports (> 4 cm/frame)
                    out[0] = cur[0] + dx;
                    out[1] = cur[1] + dy;
                    out[2] = cur[2] + dz;
                }
            };
            applyLead(craniumPos, prevShield->craniumPos, craniumLead);
            applyLead(occiputPos, prevShield->occiputPos, occiputLead);
        }

        hair::Collider shields[2];
        int nShields = 0;
        const uint32_t prio = vec.data[floorPrefix < vec.count ? floorPrefix : 0].priority;

        auto makeShield = [&](const float pos[3], float radius, const float* prevP) -> hair::Collider {
            hair::Collider c = *tmpl;
            c.shape[0] = radius;
            c.shape[1] = radius;
            c.shape[2] = 0.0f;
            c.typeBits = (c.typeBits & ~hair::kShapeMask) | hair::kShapeCapsule;
            std::memcpy(c.pos, pos, 12);
            computeDampedShieldPrevPos(pos, prevP, c.prevPos);
            c.rot[0] = c.rot[1] = c.rot[2] = 0.0f; c.rot[3] = 1.0f;
            c.prevRot[0] = c.prevRot[1] = c.prevRot[2] = 0.0f; c.prevRot[3] = 1.0f;
            c.flags    = raiseColliderFrictionFlags(c.flags, 1.0f);
            c.priority = prio;
            return c;
        };

        if (nShields < availSlots) {
            shields[nShields++] = makeShield(
                craniumLead, craniumRadius, (prevShield && prevShield->valid) ? prevShield->craniumPos : nullptr);
        }
        if (nShields < availSlots) {
            shields[nShields++] = makeShield(
                occiputLead, occiputRadius, (prevShield && prevShield->valid) ? prevShield->occiputPos : nullptr);
        }
        if (nShields == 0) return true;

        const int bodyCount   = vec.count - floorPrefix;
        const int maxBodyKeep = vec.capacity - floorPrefix - nShields;
        const int bodyKeep    = std::clamp(bodyCount, 0, std::max(0, maxBodyKeep));
        if (bodyKeep > 0) {
            std::memmove(vec.data + floorPrefix + nShields,
                         vec.data + floorPrefix,
                         static_cast<size_t>(bodyKeep) * sizeof(hair::Collider));
        }
        for (int s = 0; s < nShields; ++s) {
            vec.data[floorPrefix + s] = shields[s];
        }
        vec.count = floorPrefix + nShields + bodyKeep;
        outStats->shieldsInjected = nShields;

        if (outNextShield) {
            std::memcpy(outNextShield->craniumPos, craniumPos, 12);
            std::memcpy(outNextShield->occiputPos, occiputPos, 12);
            outNextShield->valid = true;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline void onAfterCollect(uintptr_t comp) {
    if (!g_enabled.load(std::memory_order_relaxed) || !g_boneIdxValid) return;
    if (g_diag.collectFaults.load(std::memory_order_relaxed) >= kMaxFaults) return;
    g_diag.collectCalls.fetch_add(1u, std::memory_order_relaxed);

    uintptr_t cped = 0;
    float entMat[16] = {};
    bool hasMat = false;
    if (!guardedReadCompOwner(comp, &cped, entMat, &hasMat)) {
        g_diag.collectFaults.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    if (!plausiblePtr(cped)) return;

    const uintptr_t skel = guardedGetSkelFromCPed(cped);
    if (!plausiblePtr(skel)) return;

    SkelMeta meta{};
    if (!resolveSkelMeta(skel, meta)) return;

    float curHeadPos[3], curHeadRot[4];
    if (!guardedReadBoneObjTransform(skel, meta.headBoneIdx, curHeadPos, curHeadRot)) return;

    const float tiltRad = computeHeadTiltRad(curHeadRot, meta.headUpLocal, hasMat ? entMat : nullptr);
    g_skelTiltCache.record(skel, tiltRad, g_frameStamp.load(std::memory_order_relaxed));

    ShieldPrevState prevShield{}, nextShield{};
    const bool havePrev = g_shieldPrevCache.fetch(comp, prevShield);

    FixPassStats st{};
    if (!guardedApplyShieldStrong(comp, curHeadPos, curHeadRot, meta.headUpLocal, meta.headFwdLocal,
                                  tiltRad, havePrev ? &prevShield : nullptr, &nextShield, &st)) {
        g_diag.collectFaults.fetch_add(1u, std::memory_order_relaxed);
        return;
    }

    if (nextShield.valid) g_shieldPrevCache.record(comp, nextShield);
    if (st.shieldsInjected > 0) g_diag.shieldsInjected.fetch_add(static_cast<uint32_t>(st.shieldsInjected), std::memory_order_relaxed);
    if (st.headExpanded > 0)    g_diag.headExpanded.fetch_add(static_cast<uint32_t>(st.headExpanded), std::memory_order_relaxed);
    if (st.floorPreserved > 0)  g_diag.floorPreserved.fetch_add(static_cast<uint32_t>(st.floorPreserved), std::memory_order_relaxed);
}

// ============================================================================
//  Hook 2: smhGroomInstance::UpdateBBox (0x04EDDD90) + PackBBox (0x04EDE010)
// ============================================================================
struct alignas(16) Vec4Aligned {
    float v[4];
};

inline bool guardedExpandBBox(uintptr_t   groom,
                              uintptr_t   outBox,
                              const float skelMin[3],
                              const float skelMax[3],
                              bool        hasSkelBounds,
                              const float headPos[3],
                              bool        hasHeadPos,
                              float       tiltRad,
                              bool*       outGrew) {
    *outGrew = false;
    if (!plausiblePtr(groom) || !plausiblePtr(outBox)) return true;
    __try {
        float* ob = reinterpret_cast<float*>(outBox);
        const float origLo[3] = {ob[0], ob[1], ob[2]};
        const float origHi[3] = {ob[4], ob[5], ob[6]};
        if (!isFinite3(origLo) || !isFinite3(origHi)) return true;
        for (int k = 0; k < 3; ++k) {
            if (origHi[k] < origLo[k]) return true;
        }

        float lo[3] = {origLo[0], origLo[1], origLo[2]};
        float hi[3] = {origHi[0], origHi[1], origHi[2]};

        if (hasSkelBounds && isFinite3(skelMin) && isFinite3(skelMax)) {
            bool skelOk = true;
            for (int k = 0; k < 3; ++k) {
                if (skelMax[k] < skelMin[k] || std::fabs(skelMin[k]) > 15.0f || std::fabs(skelMax[k]) > 15.0f) {
                    skelOk = false;
                    break;
                }
            }
            if (skelOk) {
                for (int k = 0; k < 3; ++k) {
                    lo[k] = std::min(lo[k], skelMin[k] - Params::kSkelMargin);
                    hi[k] = std::max(hi[k], skelMax[k] + Params::kSkelMargin);
                }
            }
        }

        if (hasHeadPos && isFinite3(headPos) &&
            std::fabs(headPos[0]) < 15.0f && std::fabs(headPos[1]) < 15.0f && std::fabs(headPos[2]) < 15.0f) {
            const float tf = computeTiltFactor(tiltRad);
            const float hMargin = Params::kHeadMarginUpright +
                                  tf * (Params::kHeadMarginTilted - Params::kHeadMarginUpright);
            for (int k = 0; k < 3; ++k) {
                const float extraNeg = (k == 2) ? Params::kDownwardBias : 0.0f;
                lo[k] = std::min(lo[k], headPos[k] - hMargin - extraNeg);
                hi[k] = std::max(hi[k], headPos[k] + hMargin);
            }
        }

        for (int k = 0; k < 3; ++k) {
            const float origSpan    = origHi[k] - origLo[k];
            const float allowedSpan = std::max(Params::kMaxBoxSpan, origSpan);
            if (hi[k] - lo[k] > allowedSpan) {
                const float center = (hasHeadPos && isFinite3(headPos))
                                         ? 0.5f * (0.5f * (origLo[k] + origHi[k]) + headPos[k])
                                         : 0.5f * (origLo[k] + origHi[k]);
                float cLo = center - 0.5f * allowedSpan;
                float cHi = center + 0.5f * allowedSpan;
                if (cLo > origLo[k]) { const float s = cLo - origLo[k]; cLo -= s; cHi -= s; }
                if (cHi < origHi[k]) { const float s = origHi[k] - cHi; cLo += s; cHi += s; }
                lo[k] = std::min(cLo, origLo[k]);
                hi[k] = std::max(cHi, origHi[k]);
            }
            if (!std::isfinite(lo[k]) || !std::isfinite(hi[k]) || hi[k] <= lo[k] + 0.01f) {
                return true;
            }
        }

        bool grew = false;
        for (int k = 0; k < 3; ++k) {
            if (lo[k] < origLo[k] - 1e-4f || hi[k] > origHi[k] + 1e-4f) {
                grew = true;
                break;
            }
        }
        if (!grew) return true;

        Vec4Aligned vLo{{lo[0], lo[1], lo[2], 0.0f}};
        Vec4Aligned vHi{{hi[0], hi[1], hi[2], 0.0f}};
        using PackFn = void(__fastcall*)(uintptr_t, const float*, const float*);
        reinterpret_cast<PackFn>(g_gameBase + smh::kPackBBoxRva)(groom, vLo.v, vHi.v);

        ob[0] = vLo.v[0]; ob[1] = vLo.v[1]; ob[2] = vLo.v[2]; ob[3] = 0.0f;
        ob[4] = vHi.v[0]; ob[5] = vHi.v[1]; ob[6] = vHi.v[2]; ob[7] = 0.0f;
        *outGrew = true;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool guardedCullBBox(uintptr_t groom, uintptr_t outBox) {
    if (!plausiblePtr(groom) || !plausiblePtr(outBox) || !g_gameBase) return true;
    __try {
        Vec4Aligned vLo{{0.0f, 0.0f, -1000.0f, 0.0f}};
        Vec4Aligned vHi{{0.0f, 0.0f, -1000.0f, 0.0f}};
        using PackFn = void(__fastcall*)(uintptr_t, const float*, const float*);
        reinterpret_cast<PackFn>(g_gameBase + smh::kPackBBoxRva)(groom, vLo.v, vHi.v);
        float* ob = reinterpret_cast<float*>(outBox);
        // Inverted/underground outBox culls strand-hair cleanly and prevents downstream BBox expansion
        ob[0] =  1.0f; ob[1] =  1.0f; ob[2] = -1000.0f; ob[3] = 0.0f;
        ob[4] = -1.0f; ob[5] = -1.0f; ob[6] = -1002.0f; ob[7] = 0.0f;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline void onUpdateBBox(uintptr_t groom, uintptr_t outBox, uintptr_t skelPtr) {
    if (g_diag.bboxFaults.load(std::memory_order_relaxed) >= kMaxFaults) return;
    if (!plausiblePtr(groom) || !plausiblePtr(outBox) || !plausiblePtr(skelPtr)) return;
    const uintptr_t hideSkel = g_povHideHairSkelObj.load(std::memory_order_acquire);
    if (hideSkel != 0 && skelPtr == hideSkel) {
        if (!guardedCullBBox(groom, outBox)) {
            g_diag.bboxFaults.fetch_add(1u, std::memory_order_relaxed);
        }
        return;
    }
    if (!g_enabled.load(std::memory_order_relaxed)) return;
    g_diag.bboxCalls.fetch_add(1u, std::memory_order_relaxed);

    float skelMin[3] = {}, skelMax[3] = {};
    const bool hasSkelBounds = smh::guardedSkelBounds(skelPtr, skelMin, skelMax);

    float headPos[3] = {}, headRot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float tiltRad = 0.0f;
    bool hasHead  = false;

    SkelMeta meta{};
    if (resolveSkelMeta(skelPtr, meta) &&
        guardedReadBoneObjTransform(skelPtr, meta.headBoneIdx, headPos, headRot)) {
        hasHead = true;
        const uint32_t curStamp = g_frameStamp.load(std::memory_order_relaxed);
        if (!g_skelTiltCache.fetchFresh(skelPtr, curStamp, 12u, tiltRad)) {
            tiltRad = computeHeadTiltRad(headRot, meta.headUpLocal, nullptr);
        }
    }

    if (!hasSkelBounds && !hasHead) return;
    bool grew = false;
    if (!guardedExpandBBox(groom, outBox, skelMin, skelMax, hasSkelBounds, headPos, hasHead, tiltRad, &grew)) {
        g_diag.bboxFaults.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    if (grew) g_diag.bboxGrown.fetch_add(1u, std::memory_order_relaxed);
}

// ============================================================================
//  Lifecycle (Install / Shutdown / Diagnostics)
// ============================================================================
inline bool install(uintptr_t gameBase) {
    if (!gameBase || addr::g_resolution.decision != addr::Decision::KnownBuild) return false;
    g_gameBase = gameBase;

    uint8_t biBytes[16] = {};
    g_boneIdxValid = false;
    if (guardedPeek(g_gameBase + kBoneIndexRva, biBytes, sizeof(biBytes))) {
        g_boneIdxValid =
            (std::memcmp(biBytes, kBoneIndexOrig, sizeof(biBytes)) == 0) ||
            (biBytes[0] == 0xE9) ||
            (biBytes[0] == 0xFF && biBytes[1] == 0x25 && biBytes[2] == 0x00 &&
             biBytes[3] == 0x00 && biBytes[4] == 0x00 && biBytes[5] == 0x00);
    }

    if (g_boneIdxValid) {
        hair::g_postCollectHook.store(&onAfterCollect, std::memory_order_release);
    }

    const bool bboxOk = hooks::job_hook::installSlot(
        g_bboxSlot, gameBase, reinterpret_cast<hooks::job_hook::JobCallback>(&onUpdateBBox));
    g_installed.store(g_boneIdxValid || bboxOk, std::memory_order_release);
    return g_boneIdxValid && bboxOk;
}

inline void shutdown(uintptr_t gameBase, bool processTerminating) {
    g_enabled.store(false, std::memory_order_relaxed);
    hair::g_postCollectHook.store(nullptr, std::memory_order_release);
    hooks::job_hook::detachSlot(g_bboxSlot, gameBase, !processTerminating);
    g_installed.store(false, std::memory_order_relaxed);
    g_skelMetaCache.clear();
    g_skelTiltCache.clear();
    g_shieldPrevCache.clear();
}

inline void logDiagnostics(void (*log)(const char*)) {
    char buf[256];
    auto u = [](const std::atomic<uint32_t>& a) { return a.load(std::memory_order_relaxed); };
    std::snprintf(buf, sizeof(buf),
                  "HairBaldFix: on=%d inst=%d scene=%d meas=%umm occ=%umm collect(calls=%u shields=%u headExp=%u floorOk=%u faults=%u) | "
                  "bbox(calls=%u grown=%u faults=%u)",
                  g_enabled.load(std::memory_order_relaxed) ? 1 : 0,
                  g_installed.load(std::memory_order_relaxed) ? 1 : 0,
                  g_sceneActive.load(std::memory_order_relaxed) ? 1 : 0,
                  u(g_diag.lastMeasMm), u(g_diag.lastOccMm),
                  u(g_diag.collectCalls), u(g_diag.shieldsInjected), u(g_diag.headExpanded),
                  u(g_diag.floorPreserved), u(g_diag.collectFaults),
                  u(g_diag.bboxCalls), u(g_diag.bboxGrown), u(g_diag.bboxFaults));
    log(buf);
}

}  // namespace ostim::hair_fix
